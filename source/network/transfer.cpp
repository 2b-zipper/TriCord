#include "network/transfer.h"
#include "log.h"
#include "utils/worker_thread.h"
#include <3ds.h>
#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <strings.h>
#include <sys/stat.h>

namespace Network {

namespace {

constexpr long UPLOAD_TIMEOUT_SECONDS = 600;
constexpr long DOWNLOAD_TIMEOUT_SECONDS = 900;
constexpr size_t TRANSFER_STACK = 128 * 1024; // mbedTLS handshakes need a roomy stack

// Body of a multipart request, produced piece by piece: text parts come from memory, files from the SD card.
struct MultipartSource {
	struct Piece {
		std::string text;
		std::string path;
		uint64_t size = 0;
	};
	std::vector<Piece> pieces;
	size_t index = 0;
	uint64_t offset = 0;
	FILE *file = nullptr;
	bool failed = false;
	const std::atomic<bool> *cancel = nullptr;

	~MultipartSource() {
		if (file) {
			fclose(file);
		}
	}

	uint64_t total() const {
		uint64_t sum = 0;
		for (const Piece &p : pieces) {
			sum += p.path.empty() ? p.text.size() : p.size;
		}
		return sum;
	}
};

size_t readMultipart(char *buffer, size_t size, size_t nitems, void *userdata) {
	auto *src = static_cast<MultipartSource *>(userdata);
	const size_t want = size * nitems;
	if (src->cancel && src->cancel->load()) {
		return CURL_READFUNC_ABORT;
	}
	size_t written = 0;
	while (written < want && src->index < src->pieces.size()) {
		MultipartSource::Piece &piece = src->pieces[src->index];
		if (piece.path.empty()) {
			const size_t left = piece.text.size() - (size_t)src->offset;
			const size_t n = std::min(left, want - written);
			memcpy(buffer + written, piece.text.data() + src->offset, n);
			written += n;
			src->offset += n;
			if (src->offset >= piece.text.size()) {
				src->index++;
				src->offset = 0;
			}
			continue;
		}
		if (!src->file) {
			src->file = fopen(piece.path.c_str(), "rb");
			if (!src->file) {
				Logger::log("[Upload] Cannot open %s", piece.path.c_str());
				src->failed = true;
				return CURL_READFUNC_ABORT;
			}
		}
		const size_t n = fread(buffer + written, 1, want - written, src->file);
		written += n;
		src->offset += n;
		if (n == 0 || src->offset >= piece.size) {
			if (src->offset < piece.size) {
				// The file shrank while it was being sent.
				src->failed = true;
				return CURL_READFUNC_ABORT;
			}
			fclose(src->file);
			src->file = nullptr;
			src->index++;
			src->offset = 0;
		}
	}
	return written;
}

struct ProgressState {
	const TransferProgress *progress;
	const std::atomic<bool> *cancel;
	bool upload;
	uint64_t lastReported = 0;
};

int onProgress(void *clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
	auto *state = static_cast<ProgressState *>(clientp);
	if (state->cancel && state->cancel->load()) {
		return 1;
	}
	const uint64_t now = (uint64_t)(state->upload ? ulnow : dlnow);
	const uint64_t total = (uint64_t)(state->upload ? ultotal : dltotal);
	// Callers redraw on progress; a report every 16KB is plenty.
	if (state->progress && *state->progress && (now - state->lastReported >= 16 * 1024 || (total && now == total))) {
		state->lastReported = now;
		(*state->progress)(now, total);
	}
	return 0;
}

size_t writeFile(void *contents, size_t size, size_t nmemb, void *userp) {
	FILE *f = static_cast<FILE *>(userp);
	return fwrite(contents, size, nmemb, f) * size;
}

size_t writeString(void *contents, size_t size, size_t nmemb, void *userp) {
	auto *body = static_cast<std::string *>(userp);
	const size_t len = size * nmemb;
	if (body->size() + len > 256 * 1024) {
		return 0; // an API reply, never this large
	}
	body->append(static_cast<char *>(contents), len);
	return len;
}

std::string randomBoundary() {
	static const char charset[] = "0123456789abcdefghijklmnopqrstuvwxyz";
	std::string b = "----TriCordBoundary";
	for (int i = 0; i < 24; i++) {
		b += charset[rand() % 36];
	}
	return b;
}

// Quotes are not allowed inside a quoted form-data file name.
std::string sanitizeName(const std::string &name) {
	std::string out;
	for (char c : name) {
		out += (c == '"' || c == '\\' || c == '\r' || c == '\n') ? '_' : c;
	}
	return out.empty() ? "file" : out;
}

void mkdirs(const std::string &path) {
	for (size_t pos = path.find('/', 6); pos != std::string::npos; pos = path.find('/', pos + 1)) {
		mkdir(path.substr(0, pos).c_str(), 0777);
	}
}

} // namespace

std::string baseName(const std::string &path) {
	const size_t slash = path.find_last_of('/');
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

uint64_t fileSize(const std::string &path) {
	struct stat st;
	if (stat(path.c_str(), &st) != 0) {
		return 0;
	}
	return (uint64_t)st.st_size;
}

std::string guessContentType(const std::string &fileName) {
	const size_t dot = fileName.find_last_of('.');
	if (dot == std::string::npos) {
		return "application/octet-stream";
	}
	std::string ext = fileName.substr(dot + 1);
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)tolower(c); });
	static const std::pair<const char *, const char *> TYPES[] = {
	    {"jpg", "image/jpeg"},  {"jpeg", "image/jpeg"}, {"png", "image/png"},        {"gif", "image/gif"},
	    {"webp", "image/webp"}, {"bmp", "image/bmp"},   {"mp4", "video/mp4"},        {"mov", "video/quicktime"},
	    {"webm", "video/webm"}, {"avi", "video/x-msvideo"}, {"mp3", "audio/mpeg"},   {"ogg", "audio/ogg"},
	    {"wav", "audio/wav"},   {"m4a", "audio/mp4"},   {"aac", "audio/aac"},        {"opus", "audio/ogg"},
	    {"flac", "audio/flac"}, {"txt", "text/plain"},  {"log", "text/plain"},       {"ini", "text/plain"},
	    {"json", "application/json"}, {"zip", "application/zip"}, {"pdf", "application/pdf"},
	    {"3dsx", "application/octet-stream"}, {"cia", "application/octet-stream"}};
	for (const auto &t : TYPES) {
		if (ext == t.first) {
			return t.second;
		}
	}
	return "application/octet-stream";
}

HttpResponse uploadMultipart(const std::string &url, const std::map<std::string, std::string> &headers,
                             const std::string &payloadJson, const std::vector<UploadFile> &files,
                             const TransferProgress &progress, const std::atomic<bool> *cancel) {
	HttpResponse response;
	const std::string boundary = randomBoundary();

	MultipartSource src;
	src.cancel = cancel;
	src.pieces.push_back({"--" + boundary +
	                          "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\n"
	                          "Content-Type: application/json\r\n\r\n" +
	                          payloadJson + "\r\n",
	                      "", 0});
	for (size_t i = 0; i < files.size(); i++) {
		const UploadFile &f = files[i];
		const uint64_t size = fileSize(f.path);
		if (size == 0) {
			response.error = "empty or missing file";
			return response;
		}
		const std::string type = f.contentType.empty() ? guessContentType(f.name) : f.contentType;
		src.pieces.push_back({"--" + boundary + "\r\nContent-Disposition: form-data; name=\"files[" +
		                          std::to_string(i) + "]\"; filename=\"" + sanitizeName(f.name) +
		                          "\"\r\nContent-Type: " + type + "\r\n\r\n",
		                      "", 0});
		src.pieces.push_back({"", f.path, size});
		src.pieces.push_back({"\r\n", "", 0});
	}
	src.pieces.push_back({"--" + boundary + "--\r\n", "", 0});

	CURL *easy = curl_easy_init();
	if (!easy) {
		response.error = "curl_easy_init failed";
		return response;
	}

	HttpRequest request{url, "POST", "", headers, UPLOAD_TIMEOUT_SECONDS};
	request.headers["Content-Type"] = "multipart/form-data; boundary=" + boundary;
	// curl would wait for a "100 Continue" before every large body.
	request.headers["Expect"] = "";
	curl_slist *list = prepareTransfer(easy, request, response);

	curl_easy_setopt(easy, CURLOPT_POSTFIELDS, nullptr);
	curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)src.total());
	curl_easy_setopt(easy, CURLOPT_READFUNCTION, readMultipart);
	curl_easy_setopt(easy, CURLOPT_READDATA, &src);
	curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, writeString);
	curl_easy_setopt(easy, CURLOPT_WRITEDATA, &response.body);
	// No timeout on a slow link as long as bytes keep moving.
	curl_easy_setopt(easy, CURLOPT_TIMEOUT, 0L);
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 64L);
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 60L);
	curl_easy_setopt(easy, CURLOPT_UPLOAD_BUFFERSIZE, 64L * 1024L);

	ProgressState state{&progress, cancel, true};
	curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, onProgress);
	curl_easy_setopt(easy, CURLOPT_XFERINFODATA, &state);

	const CURLcode rc = curl_easy_perform(easy);
	curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &response.statusCode);
	if (rc != CURLE_OK) {
		response.error = src.failed ? "file read error" : curl_easy_strerror(rc);
	}
	response.success = rc == CURLE_OK && response.statusCode >= 200 && response.statusCode < 300;
	Logger::log("[Upload] %s -> %ld (%s), %llu bytes", url.c_str(), response.statusCode,
	            rc == CURLE_OK ? "ok" : response.error.c_str(), (unsigned long long)src.total());

	curl_slist_free_all(list);
	curl_easy_cleanup(easy);
	return response;
}

HttpResponse downloadToFile(const std::string &url, const std::string &path, const TransferProgress &progress,
                            const std::atomic<bool> *cancel) {
	HttpResponse response;
	mkdirs(path);
	const std::string part = path + ".part";
	FILE *f = fopen(part.c_str(), "wb");
	if (!f) {
		response.error = "cannot write to SD card";
		return response;
	}
	// The SD card is far faster with large writes.
	setvbuf(f, nullptr, _IOFBF, 64 * 1024);

	CURL *easy = curl_easy_init();
	if (!easy) {
		fclose(f);
		remove(part.c_str());
		response.error = "curl_easy_init failed";
		return response;
	}
	HttpRequest request{url, "GET", "", {}, DOWNLOAD_TIMEOUT_SECONDS};
	curl_slist *list = prepareTransfer(easy, request, response);
	curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, writeFile);
	curl_easy_setopt(easy, CURLOPT_WRITEDATA, f);
	curl_easy_setopt(easy, CURLOPT_TIMEOUT, 0L);
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 64L);
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 45L);
	curl_easy_setopt(easy, CURLOPT_BUFFERSIZE, 64L * 1024L);
	// Media is already compressed; asking for gzip would only cost CPU.
	curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, nullptr);

	ProgressState state{&progress, cancel, false};
	curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, onProgress);
	curl_easy_setopt(easy, CURLOPT_XFERINFODATA, &state);

	const CURLcode rc = curl_easy_perform(easy);
	curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &response.statusCode);
	const bool writeOk = fclose(f) == 0;
	response.success = rc == CURLE_OK && writeOk && response.statusCode >= 200 && response.statusCode < 300;
	if (rc != CURLE_OK) {
		response.error = curl_easy_strerror(rc);
	} else if (!writeOk) {
		response.error = "SD card write error";
	}
	curl_slist_free_all(list);
	curl_easy_cleanup(easy);

	if (response.success) {
		remove(path.c_str());
		if (rename(part.c_str(), path.c_str()) != 0) {
			response.success = false;
			response.error = "rename failed";
		}
	}
	if (!response.success) {
		remove(part.c_str());
		Logger::log("[Download] %s failed: %ld %s", url.c_str(), response.statusCode, response.error.c_str());
	}
	return response;
}

namespace {

std::mutex queueMutex;
std::condition_variable queueCv;
std::deque<std::function<void()>> jobs;
Utils::WorkerThread worker;
bool started = false;
bool stopping = false;
std::atomic<bool> cancelAll{false};

void workerLoop(std::atomic<size_t> *queued) {
	for (;;) {
		std::function<void()> job;
		{
			std::unique_lock<std::mutex> lock(queueMutex);
			queueCv.wait(lock, [] { return stopping || !jobs.empty(); });
			if (stopping) {
				return;
			}
			job = std::move(jobs.front());
			jobs.pop_front();
		}
		job();
		queued->fetch_sub(1);
	}
}

} // namespace

const std::atomic<bool> *TransferQueue::cancelFlag() { return &cancelAll; }

TransferQueue &TransferQueue::getInstance() {
	static TransferQueue instance;
	return instance;
}

void TransferQueue::ensureStarted() {
	if (started) {
		return;
	}
	started = true;
	stopping = false;
	// One step below the UI so uploads never stall rendering.
	worker.start([this] { workerLoop(&queued); }, 1, TRANSFER_STACK);
}

void TransferQueue::enqueue(std::function<void()> job) {
	std::lock_guard<std::mutex> lock(queueMutex);
	ensureStarted();
	jobs.push_back(std::move(job));
	queued.fetch_add(1);
	queueCv.notify_one();
}

void TransferQueue::shutdown() {
	{
		std::lock_guard<std::mutex> lock(queueMutex);
		if (!started) {
			return;
		}
		stopping = true;
		cancelAll = true;
		jobs.clear();
		queueCv.notify_all();
	}
	worker.join();
	started = false;
}

} // namespace Network

namespace Network {

namespace {

struct StreamState {
	CURL *easy;
	uint64_t offset;
	const StreamStart *onStart;
	const StreamData *onData;
	bool started = false;
	bool refused = false;
};

size_t streamWrite(void *contents, size_t size, size_t nmemb, void *userp) {
	auto *st = static_cast<StreamState *>(userp);
	const size_t len = size * nmemb;
	if (!st->started) {
		st->started = true;
		long code = 0;
		curl_off_t length = -1;
		curl_easy_getinfo(st->easy, CURLINFO_RESPONSE_CODE, &code);
		curl_easy_getinfo(st->easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
		// 206: the range asked for. 200: the server ignored Range, the body starts at byte 0.
		const uint64_t start = code == 206 ? st->offset : 0;
		const uint64_t total = length >= 0 ? start + (uint64_t)length : 0;
		if (code < 200 || code >= 300 || !(*st->onStart)(start, total)) {
			st->refused = true;
			return 0;
		}
	}
	return (*st->onData)(contents, len) ? len : 0;
}

} // namespace

HttpResponse streamGet(const std::string &url, uint64_t offset, const StreamStart &onStart, const StreamData &onData,
                       const std::atomic<bool> *cancel) {
	HttpResponse response;
	CURL *easy = curl_easy_init();
	if (!easy) {
		response.error = "curl_easy_init failed";
		return response;
	}
	HttpRequest request{url, "GET", "", {}, DOWNLOAD_TIMEOUT_SECONDS};
	curl_slist *list = prepareTransfer(easy, request, response);
	StreamState state{easy, offset, &onStart, &onData};
	curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, streamWrite);
	curl_easy_setopt(easy, CURLOPT_WRITEDATA, &state);
	curl_easy_setopt(easy, CURLOPT_TIMEOUT, 0L);
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 64L);
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 30L);
	curl_easy_setopt(easy, CURLOPT_BUFFERSIZE, 64L * 1024L);
	curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, nullptr);
	char range[32];
	if (offset > 0) {
		snprintf(range, sizeof(range), "%llu-", (unsigned long long)offset);
		curl_easy_setopt(easy, CURLOPT_RANGE, range);
	}
	ProgressState progress{nullptr, cancel, false};
	curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, onProgress);
	curl_easy_setopt(easy, CURLOPT_XFERINFODATA, &progress);

	const CURLcode rc = curl_easy_perform(easy);
	curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &response.statusCode);
	response.success = rc == CURLE_OK && response.statusCode >= 200 && response.statusCode < 300;
	if (rc != CURLE_OK) {
		response.error = curl_easy_strerror(rc);
	}
	curl_slist_free_all(list);
	curl_easy_cleanup(easy);
	return response;
}

} // namespace Network
