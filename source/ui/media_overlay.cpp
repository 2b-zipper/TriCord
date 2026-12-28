#include "ui/media_overlay.h"
#include "core/i18n.h"
#include "discord/discord_client.h"
#include "log.h"
#include "media/media_player.h"
#include "network/transfer.h"
#include "ui/image_manager.h"
#include "ui/screen_manager.h"
#include "utils/redraw.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-function"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_ASSERT(x) ((void)0)
#include "stb_image_write.h"
#pragma GCC diagnostic pop

namespace UI {

namespace {

constexpr float ROW_H = 24.0f;
constexpr float LIST_TOP = 30.0f;
constexpr float LIST_BOTTOM = 214.0f;
constexpr size_t MAX_FILES = 10;
constexpr size_t MAX_ENTRIES = 2000;
constexpr uint64_t FREE_UPLOAD_LIMIT = 10ull * 1024 * 1024;
constexpr int CAM_W = 640;
constexpr int CAM_H = 480;
constexpr const char *DOWNLOAD_DIR = "sdmc:/3ds/TriCord/downloads";
constexpr const char *PHOTO_DIR = "sdmc:/3ds/TriCord/photos";

std::mutex toastMutex;
std::vector<std::string> toasts;

void pushToast(const std::string &text) {
	std::lock_guard<std::mutex> lock(toastMutex);
	toasts.push_back(text);
	Utils::requestRedraw();
}

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
	return s;
}

std::string extensionOf(const std::string &name) {
	const size_t dot = name.find_last_of('.');
	return dot == std::string::npos ? "" : lower(name.substr(dot + 1));
}

bool isImageName(const std::string &name) {
	const std::string e = extensionOf(name);
	return e == "jpg" || e == "jpeg" || e == "png" || e == "bmp" || e == "gif";
}

bool isMediaName(const std::string &name) {
	const std::string e = extensionOf(name);
	return e == "mp4" || e == "mov" || e == "m4v" || e == "webm" || e == "mkv" || e == "mp3" || e == "ogg" ||
	       e == "opus" || e == "wav" || e == "m4a" || e == "aac" || e == "flac" || e == "oga";
}

std::string formatSize(uint64_t bytes) {
	char buf[32];
	if (bytes >= 1024ull * 1024) {
		snprintf(buf, sizeof(buf), "%.1f MB", bytes / (1024.0 * 1024.0));
	} else if (bytes >= 1024) {
		snprintf(buf, sizeof(buf), "%.0f KB", bytes / 1024.0);
	} else {
		snprintf(buf, sizeof(buf), "%u B", (unsigned)bytes);
	}
	return buf;
}

std::string formatTime(float seconds) {
	if (seconds < 0 || !std::isfinite(seconds)) {
		seconds = 0;
	}
	const int s = (int)seconds;
	char buf[16];
	if (s >= 3600) {
		snprintf(buf, sizeof(buf), "%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
	} else {
		snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
	}
	return buf;
}

// Cuts text so it fits in maxW, without splitting a UTF-8 sequence.
std::string fitText(const std::string &text, float scale, float maxW) {
	if (measureText(text, scale, scale) <= maxW) {
		return text;
	}
	std::string s = text;
	while (!s.empty() && measureText(s + "...", scale, scale) > maxW) {
		s.pop_back();
		while (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0x80) {
			s.pop_back();
		}
		if (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0xC0) {
			s.pop_back();
		}
	}
	return s + "...";
}

std::string singleLine(std::string s) {
	std::replace(s.begin(), s.end(), '\n', ' ');
	std::replace(s.begin(), s.end(), '\r', ' ');
	return s;
}

void mkdirs(const std::string &path) {
	for (size_t pos = path.find('/', 6); pos != std::string::npos; pos = path.find('/', pos + 1)) {
		mkdir(path.substr(0, pos).c_str(), 0777);
	}
	mkdir(path.c_str(), 0777);
}

std::string uniquePath(const std::string &dir, const std::string &name) {
	std::string safe;
	for (char c : name) {
		safe += (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' ||
		         c == '|')
		            ? '_'
		            : c;
	}
	if (safe.empty()) {
		safe = "file";
	}
	std::string path = dir + "/" + safe;
	const size_t dot = safe.find_last_of('.');
	const std::string stem = dot == std::string::npos ? safe : safe.substr(0, dot);
	const std::string ext = dot == std::string::npos ? "" : safe.substr(dot);
	for (int i = 1; Network::fileSize(path) > 0 && i < 1000; i++) {
		path = dir + "/" + stem + " (" + std::to_string(i) + ")" + ext;
	}
	return path;
}

bool copyFile(const std::string &from, const std::string &to) {
	FILE *in = fopen(from.c_str(), "rb");
	if (!in) {
		return false;
	}
	FILE *out = fopen(to.c_str(), "wb");
	if (!out) {
		fclose(in);
		return false;
	}
	std::vector<char> buf(64 * 1024);
	bool ok = true;
	size_t n;
	while ((n = fread(buf.data(), 1, buf.size(), in)) > 0) {
		if (fwrite(buf.data(), 1, n, out) != n) {
			ok = false;
			break;
		}
	}
	fclose(in);
	ok = fclose(out) == 0 && ok;
	if (!ok) {
		remove(to.c_str());
	}
	return ok;
}

void drawButton(float x, float y, float w, float h, const std::string &label, bool highlighted = false) {
	drawRoundedRect(x, y, 0.6f, w, h, 8.0f,
	                highlighted ? ScreenManager::colorAccent() : ScreenManager::colorBackgroundLight());
	const float scale = 0.45f;
	const std::string text = fitText(label, scale, w - 8.0f);
	drawText(x + (w - measureText(text, scale, scale)) / 2.0f, y + (h - 14.0f) / 2.0f, 0.65f, scale, scale,
	         highlighted ? ScreenManager::colorWhite() : ScreenManager::colorText(), text);
}

bool touched(const touchPosition &t, float x, float y, float w, float h) {
	return t.px >= x && t.px <= x + w && t.py >= y && t.py <= y + h;
}

void drawHeader(const std::string &title) {
	C2D_DrawRectSolid(0, 0, 0.5f, 400, 26, ScreenManager::colorBackgroundDark());
	drawText(10.0f, 5.0f, 0.55f, 0.55f, 0.55f, ScreenManager::colorText(), fitText(title, 0.55f, 380.0f));
	C2D_DrawRectSolid(0, 26, 0.55f, 400, 1, ScreenManager::colorSeparator());
}

void drawHints(const std::string &hints) {
	C2D_DrawRectSolid(0, 218, 0.7f, 320, 22, ScreenManager::colorBackgroundDark());
	drawText(8.0f, 222.0f, 0.75f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), fitText(hints, 0.4f, 304.0f));
}

void drawPlayIcon(float cx, float cy, float size, bool playing, u32 color) {
	if (playing) {
		C2D_DrawRectSolid(cx - size * 0.45f, cy - size * 0.5f, 0.7f, size * 0.3f, size, color);
		C2D_DrawRectSolid(cx + size * 0.15f, cy - size * 0.5f, 0.7f, size * 0.3f, size, color);
	} else {
		C2D_DrawTriangle(cx - size * 0.4f, cy - size * 0.5f, color, cx - size * 0.4f, cy + size * 0.5f, color,
		                 cx + size * 0.5f, cy, color, 0.7f);
	}
}

inline u32 tileIndex(int x, int y, int tw) {
	return ((((y >> 3) * (tw >> 3) + (x >> 3)) << 6) +
	        ((x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3)));
}

std::string keyboard(const std::string &hint, const std::string &initial) {
	SwkbdState swkbd;
	static char buf[2001];
	buf[0] = '\0';
	swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, 2000);
	swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT | SWKBD_DARKEN_TOP_SCREEN | SWKBD_ALLOW_HOME | SWKBD_ALLOW_RESET |
	                             SWKBD_ALLOW_POWER | SWKBD_MULTILINE);
	if (!initial.empty()) {
		swkbdSetInitialText(&swkbd, initial.c_str());
	}
	swkbdSetHintText(&swkbd, hint.c_str());
	swkbdSetButton(&swkbd, SWKBD_BUTTON_LEFT, TR("common.cancel").c_str(), true);
	swkbdSetButton(&swkbd, SWKBD_BUTTON_RIGHT, TR("common.confirm").c_str(), true);
	const SwkbdButton button = swkbdInputText(&swkbd, buf, sizeof(buf));
	if (button != SWKBD_BUTTON_RIGHT) {
		return initial;
	}
	std::string text = buf;
	const size_t first = text.find_first_not_of(" \n\r\t");
	if (first == std::string::npos) {
		return "";
	}
	return text.substr(first, text.find_last_not_of(" \n\r\t") - first + 1);
}

} // namespace

// ---- classification ---------------------------------------------------------------------------

bool MediaOverlay::isVideo(const Discord::Attachment &a) {
	if (a.content_type.rfind("video/", 0) == 0) {
		return true;
	}
	const std::string e = extensionOf(a.filename);
	return e == "mp4" || e == "mov" || e == "m4v" || e == "webm" || e == "mkv";
}

bool MediaOverlay::isAudio(const Discord::Attachment &a) {
	if (a.content_type.rfind("audio/", 0) == 0) {
		return true;
	}
	const std::string e = extensionOf(a.filename);
	return e == "mp3" || e == "ogg" || e == "opus" || e == "wav" || e == "m4a" || e == "aac" || e == "flac" ||
	       e == "oga";
}

bool MediaOverlay::isImage(const Discord::Attachment &a) {
	return a.content_type.rfind("image/", 0) == 0 || isImageName(a.filename);
}

// ---- lifetime ---------------------------------------------------------------------------------

MediaOverlay::MediaOverlay() : pinsState(std::make_shared<std::atomic<int>>(0)) {}

MediaOverlay::~MediaOverlay() {
	close();
	previewThread.join();
	camThread.join();
	if (previewTiled.pixels) {
		free(previewTiled.pixels);
		previewTiled.pixels = nullptr;
	}
	free(camRgb);
	free(camBuf);
	free(camLast);
	free(camTiled);
	if (camTexOk) {
		C3D_TexDelete(&camTex);
	}
}

bool MediaOverlay::isAnimating() const {
	switch (mode) {
	case Mode::PLAYER:
		return Media::Player::status() != Media::PlayerStatus::IDLE;
	case Mode::CAMERA:
		return true;
	case Mode::PINS:
		return pinsState && pinsState->load() == 0;
	case Mode::NONE:
		return false;
	default:
		return previewBusy.load() || previewWanted != previewShown;
	}
}

void MediaOverlay::close() {
	if (mode == Mode::PLAYER) {
		Media::Player::close();
	}
	if (camActive) {
		stopCamera();
	}
	// The camera buffers are large (1.5 MB with the texture): give them back between uses.
	if (camSaving.load() != 1) {
		camThread.join();
		free(camRgb);
		camRgb = nullptr;
		free(camBuf);
		camBuf = nullptr;
		free(camLast);
		camLast = nullptr;
		free(camTiled);
		camTiled = nullptr;
		if (camTexOk) {
			C3D_TexDelete(&camTex);
			camTexOk = false;
		}
	}
	freePreview();
	mode = Mode::NONE;
	Utils::requestRedraw();
}

void MediaOverlay::flushToasts() {
	std::vector<std::string> pendingToasts;
	{
		std::lock_guard<std::mutex> lock(toastMutex);
		pendingToasts.swap(toasts);
	}
	if (!pendingToasts.empty()) {
		ScreenManager::getInstance().showToast(pendingToasts.back());
	}
}

void MediaOverlay::downloadAttachment(const Discord::Attachment &attachment) {
	const std::string url = attachment.url.empty() ? attachment.proxy_url : attachment.url;
	if (url.empty()) {
		return;
	}
	mkdirs(DOWNLOAD_DIR);
	const std::string path = uniquePath(DOWNLOAD_DIR, attachment.filename);
	ScreenManager::getInstance().showToast(Core::I18n::format(TR("media.downloading"), attachment.filename));
	Network::TransferQueue::getInstance().enqueue([url, path]() {
		Network::HttpResponse resp = Network::downloadToFile(url, path, nullptr, Network::TransferQueue::cancelFlag());
		pushToast(resp.success ? Core::I18n::format(TR("media.saved"), path)
		                       : Core::I18n::format(TR("media.download_failed"), resp.error));
	});
}

// ---- opening ----------------------------------------------------------------------------------

void MediaOverlay::openSourceMenu(const std::string &caption) {
	close();
	if (camSaving.load() != 1) {
		camSaving = 0; // a photo finished after the overlay was closed is not sent by surprise
	}
	mode = Mode::SOURCE_MENU;
	menuIndex = 0;
	pending = SendRequest();
	pending.caption = caption;
	picked.clear();
}

void MediaOverlay::openPlayer(const Discord::Attachment &attachment) {
	close();
	current = attachment;
	mode = Mode::PLAYER;
	seekDragging = false;
	if (!Media::Player::available()) {
		ScreenManager::getInstance().showToast(TR("media.no_player"));
		mode = Mode::NONE;
		return;
	}
	Media::Player::open(attachment.url.empty() ? attachment.proxy_url : attachment.url, attachment.filename,
	                    attachment.size > 0 ? (uint64_t)attachment.size : 0);
}

void MediaOverlay::openImage(const Discord::Attachment &attachment, const std::string &url) {
	close();
	current = attachment;
	imageUrl = url;
	zoom = 1.0f;
	panX = panY = 0.0f;
	mode = Mode::IMAGE;
}

void MediaOverlay::openPins(const std::string &channelId) {
	close();
	mode = Mode::PINS;
	pinsChannel = channelId;
	pins.clear();
	pinIndex = 0;
	// Fresh shared state: a late reply for a previous channel must not land here.
	pinsState = std::make_shared<std::atomic<int>>(0);
	pinsResult = std::make_shared<std::vector<Discord::Message>>();
	pinsMutex = std::make_shared<std::mutex>();
	auto state = pinsState;
	auto result = pinsResult;
	auto mutex = pinsMutex;
	Discord::DiscordClient::getInstance().fetchPinnedMessages(
	    channelId, [state, result, mutex](const std::vector<Discord::Message> &messages) {
		    {
			    std::lock_guard<std::mutex> lock(*mutex);
			    *result = messages;
		    }
		    state->store(1);
		    Utils::requestRedraw();
	    });
}

// ---- input ------------------------------------------------------------------------------------

bool MediaOverlay::stepSelection(u32 kDown, u32 kHeld, int &index, int count, int page) {
	if (count <= 0) {
		return false;
	}
	int step = 0;
	if (kDown & (KEY_DOWN | KEY_CPAD_DOWN)) {
		step = 1;
		repeatFrames = 0;
	} else if (kDown & (KEY_UP | KEY_CPAD_UP)) {
		step = -1;
		repeatFrames = 0;
	} else if (kDown & KEY_RIGHT) {
		step = page;
	} else if (kDown & KEY_LEFT) {
		step = -page;
	} else if (kHeld & (KEY_DOWN | KEY_UP | KEY_CPAD_DOWN | KEY_CPAD_UP)) {
		if (++repeatFrames > 18 && repeatFrames % 4 == 0) {
			step = (kHeld & (KEY_DOWN | KEY_CPAD_DOWN)) ? 1 : -1;
		}
	} else {
		repeatFrames = 0;
	}
	if (step == 0) {
		return false;
	}
	const int old = index;
	index = std::clamp(index + step, 0, count - 1);
	return index != old;
}

void MediaOverlay::update(u32 kDown, u32 kHeld) {
	if (kDown) {
		Utils::requestRedraw();
	}
	pumpPreview();
	switch (mode) {
	case Mode::SOURCE_MENU:
		updateSourceMenu(kDown, kHeld);
		break;
	case Mode::FILES:
		updateFiles(kDown, kHeld);
		break;
	case Mode::CAMERA:
		updateCamera(kDown, kHeld);
		break;
	case Mode::CONFIRM:
		updateConfirm(kDown, kHeld);
		break;
	case Mode::PLAYER:
		updatePlayer(kDown, kHeld);
		break;
	case Mode::IMAGE:
		updateImage(kDown, kHeld);
		break;
	case Mode::PINS:
		updatePins(kDown, kHeld);
		break;
	case Mode::NONE:
		break;
	}
}

namespace {
struct Source {
	const char *key;
	const char *dir; // nullptr: camera
};
const Source SOURCES[] = {{"media.source.camera", nullptr},
                          {"media.source.album", "sdmc:/DCIM"},
                          {"media.source.sd", "sdmc:/"},
                          {"media.source.downloads", DOWNLOAD_DIR},
                          {"media.source.photos", PHOTO_DIR}};
constexpr int SOURCE_COUNT = sizeof(SOURCES) / sizeof(SOURCES[0]);
} // namespace

void MediaOverlay::updateSourceMenu(u32 kDown, u32 kHeld) {
	stepSelection(kDown, kHeld, menuIndex, SOURCE_COUNT, 1);
	int chosen = -1;
	if (kDown & KEY_A) {
		chosen = menuIndex;
	}
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		for (int i = 0; i < SOURCE_COUNT; i++) {
			if (touched(t, 20, 36 + i * 34.0f, 280, 30)) {
				chosen = i;
			}
		}
		if (touched(t, 20, 36 + SOURCE_COUNT * 34.0f, 280, 30)) {
			close();
			return;
		}
	}
	if (kDown & KEY_B) {
		close();
		return;
	}
	if (chosen < 0) {
		return;
	}
	menuIndex = chosen;
	if (!SOURCES[chosen].dir) {
		if (startCamera()) {
			mode = Mode::CAMERA;
		} else {
			ScreenManager::getInstance().showToast(TR("media.camera_failed"));
		}
		return;
	}
	std::string dir = SOURCES[chosen].dir;
	if (dir != "sdmc:/") {
		mkdirs(dir);
	}
	openDir(dir);
	mode = Mode::FILES;
}

void MediaOverlay::openDir(const std::string &dir) {
	currentDir = dir;
	entries.clear();
	fileIndex = 0;
	fileScroll = 0.0f;
	DIR *d = opendir(dir.c_str());
	if (!d) {
		ScreenManager::getInstance().showToast(TR("media.cannot_open_dir"));
		return;
	}
	const std::string prefix = dir.back() == '/' ? dir : dir + "/";
	while (struct dirent *e = readdir(d)) {
		if (e->d_name[0] == '.' || entries.size() >= MAX_ENTRIES) {
			continue;
		}
		FileEntry entry;
		entry.name = e->d_name;
		struct stat st;
		if (stat((prefix + entry.name).c_str(), &st) == 0) {
			entry.dir = S_ISDIR(st.st_mode);
			entry.size = (uint64_t)st.st_size;
		} else {
			entry.dir = e->d_type == DT_DIR;
		}
		entries.push_back(entry);
	}
	closedir(d);
	// The camera names photos in increasing order: newest first in the album.
	const bool newestFirst = dir.rfind("sdmc:/DCIM", 0) == 0 || dir == PHOTO_DIR;
	std::sort(entries.begin(), entries.end(), [newestFirst](const FileEntry &a, const FileEntry &b) {
		if (a.dir != b.dir) {
			return a.dir;
		}
		const std::string la = lower(a.name), lb = lower(b.name);
		return newestFirst ? la > lb : la < lb;
	});
}

void MediaOverlay::chooseFile(const std::string &path) {
	if (picked.empty()) {
		pending.paths = {path};
	} else {
		picked.insert(path);
		pending.paths.assign(picked.begin(), picked.end());
	}
	goToConfirm(Mode::FILES);
}

void MediaOverlay::goToConfirm(Mode from) {
	confirmReturn = from;
	confirmIndex = 0;
	mode = Mode::CONFIRM;
	if (!pending.paths.empty() && isImageName(pending.paths.front())) {
		requestPreview(pending.paths.front());
	}
}

void MediaOverlay::updateFiles(u32 kDown, u32 kHeld) {
	const int visibleRows = (int)((LIST_BOTTOM - LIST_TOP) / ROW_H);
	const int count = (int)entries.size();
	stepSelection(kDown, kHeld, fileIndex, count, visibleRows);

	// Touch: drag scrolls, tap selects, tapping the selected row opens it.
	int tapped = -1;
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		touchDragging = t.py >= LIST_TOP && t.py < LIST_BOTTOM;
		touchStartY = t.py;
		touchStartScroll = fileScroll;
		touchMoved = false;
		if (t.py >= 218) {
			if (t.px < 106) {
				kDown |= KEY_B;
			} else if (t.px < 212) {
				kDown |= KEY_Y;
			} else {
				kDown |= KEY_X;
			}
		}
	} else if ((kHeld & KEY_TOUCH) && touchDragging) {
		touchPosition t;
		hidTouchRead(&t);
		if (std::abs(t.py - touchStartY) > 6) {
			touchMoved = true;
		}
		if (touchMoved) {
			const float maxScroll = std::max(0.0f, count * ROW_H - (LIST_BOTTOM - LIST_TOP));
			fileScroll = std::clamp(touchStartScroll - (t.py - touchStartY), 0.0f, maxScroll);
		}
	} else if (touchDragging) {
		// released
		if (!touchMoved) {
			const int row = (int)((touchStartY - LIST_TOP + fileScroll) / ROW_H);
			if (row >= 0 && row < count) {
				if (row == fileIndex) {
					tapped = row;
				}
				fileIndex = row;
			}
		}
		touchDragging = false;
	}

	if (!touchDragging) {
		const float top = fileIndex * ROW_H;
		if (top < fileScroll) {
			fileScroll = top;
		} else if (top + ROW_H > fileScroll + (LIST_BOTTOM - LIST_TOP)) {
			fileScroll = top + ROW_H - (LIST_BOTTOM - LIST_TOP);
		}
	}

	const std::string prefix = currentDir.back() == '/' ? currentDir : currentDir + "/";
	const FileEntry *sel = (fileIndex >= 0 && fileIndex < count) ? &entries[fileIndex] : nullptr;
	if (sel && !sel->dir && isImageName(sel->name) && sel->size < 12 * 1024 * 1024) {
		requestPreview(prefix + sel->name);
	} else {
		requestPreview("");
	}

	if (kDown & KEY_B) {
		if (currentDir == "sdmc:/" || currentDir.size() <= 6) {
			mode = Mode::SOURCE_MENU;
			freePreview();
			return;
		}
		std::string parent = currentDir;
		if (parent.back() == '/') {
			parent.pop_back();
		}
		const std::string leaving = parent.substr(parent.find_last_of('/') + 1);
		parent = parent.substr(0, parent.find_last_of('/'));
		if (parent == "sdmc:") {
			parent = "sdmc:/";
		}
		openDir(parent);
		for (int i = 0; i < (int)entries.size(); i++) {
			if (entries[i].name == leaving) {
				fileIndex = i;
			}
		}
		return;
	}
	if (!sel) {
		return;
	}
	if ((kDown & KEY_Y) && !sel->dir) {
		const std::string path = prefix + sel->name;
		if (!picked.erase(path)) {
			if (picked.size() >= MAX_FILES) {
				ScreenManager::getInstance().showToast(TR("media.too_many_files"));
			} else {
				picked.insert(path);
			}
		}
		return;
	}
	if ((kDown & KEY_X) && !picked.empty()) {
		pending.paths.assign(picked.begin(), picked.end());
		goToConfirm(Mode::FILES);
		return;
	}
	if ((kDown & KEY_A) || tapped >= 0) {
		if (sel->dir) {
			openDir(prefix + sel->name);
		} else {
			chooseFile(prefix + sel->name);
		}
	}
}

void MediaOverlay::editCaption() { pending.caption = keyboard(TR("media.caption_hint"), pending.caption); }

void MediaOverlay::updateConfirm(u32 kDown, u32 kHeld) {
	constexpr int OPTIONS = 4;
	stepSelection(kDown, kHeld, confirmIndex, OPTIONS, 1);
	int chosen = -1;
	if (kDown & KEY_A) {
		chosen = confirmIndex;
	}
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		for (int i = 0; i < OPTIONS; i++) {
			if (touched(t, 20, 60 + i * 36.0f, 280, 32)) {
				chosen = i;
				confirmIndex = i;
			}
		}
	}
	if (kDown & KEY_Y) {
		chosen = 1;
	}
	if (kDown & KEY_B) {
		chosen = 3;
	}
	switch (chosen) {
	case 0: {
		SendRequest request = pending;
		const Mode back = confirmReturn;
		close();
		(void)back;
		if (onSend) {
			onSend(request);
		}
		break;
	}
	case 1:
		editCaption();
		break;
	case 2:
		pending.spoiler = !pending.spoiler;
		break;
	case 3:
		mode = confirmReturn;
		if (mode == Mode::CAMERA && !startCamera()) {
			mode = Mode::SOURCE_MENU;
		}
		freePreview();
		break;
	default:
		break;
	}
}

// ---- camera -----------------------------------------------------------------------------------

bool MediaOverlay::startCamera() {
	if (camActive) {
		return true;
	}
	if (R_FAILED(camInit())) {
		Logger::log("[Camera] camInit failed");
		return false;
	}
	const u32 sel = camInner ? SELECT_IN1 : SELECT_OUT1;
	CAMU_SetSize(sel, SIZE_VGA, CONTEXT_A);
	CAMU_SetOutputFormat(sel, OUTPUT_RGB_565, CONTEXT_A);
	CAMU_SetFrameRate(sel, FRAME_RATE_15);
	CAMU_SetNoiseFilter(sel, true);
	CAMU_SetAutoExposure(sel, true);
	CAMU_SetAutoWhiteBalance(sel, true);
	CAMU_SetTrimming(PORT_CAM1, false);
	CAMU_GetMaxBytes(&camTransfer, CAM_W, CAM_H);
	CAMU_SetTransferBytes(PORT_CAM1, camTransfer, CAM_W, CAM_H);
	const size_t frameBytes = CAM_W * CAM_H * 2;
	if (!camBuf) {
		camBuf = (u16 *)malloc(frameBytes);
	}
	if (!camLast) {
		camLast = (u16 *)malloc(frameBytes);
	}
	if (!camTiled) {
		camTiled = (u16 *)malloc(1024 * CAM_H * 2); // texture rows 0..479 of the 1024x512 texture
	}
	if (!camTexOk) {
		camTexOk = C3D_TexInit(&camTex, 1024, 512, GPU_RGB565);
		if (camTexOk) {
			memset(camTex.data, 0, camTex.size);
			C3D_TexFlush(&camTex);
			C3D_TexSetFilter(&camTex, GPU_LINEAR, GPU_LINEAR);
		}
	}
	if (!camBuf || !camLast || !camTiled || !camTexOk || R_FAILED(CAMU_Activate(sel))) {
		camExit();
		return false;
	}
	camActive = true;
	camFrame = false;
	camNewFrame = false;
	camRestarts = 0;
	camRun = true;
	// Above the UI so a frame is always re-armed in time; it sleeps in the kernel between frames.
	camCaptureThread.start([this]() { captureLoop(); }, -1, 16 * 1024, true);
	if (!camCaptureThread.joinable()) {
		camRun = false;
		CAMU_Activate(SELECT_NONE);
		camExit();
		camActive = false;
		return false;
	}
	return true;
}

void MediaOverlay::captureLoop() {
	const u32 frameBytes = CAM_W * CAM_H * 2;
	Handle events[2] = {0, 0}; // [0] buffer overrun, [1] frame received
	CAMU_GetBufferErrorInterruptEvent(&events[0], PORT_CAM1);
	CAMU_ClearBuffer(PORT_CAM1);
	CAMU_StartCapture(PORT_CAM1);
	int timeouts = 0;

	while (camRun.load()) {
		if (!events[1] &&
		    R_FAILED(CAMU_SetReceiving(&events[1], camBuf, PORT_CAM1, frameBytes, (s16)camTransfer))) {
			events[1] = 0;
			svcSleepThread(20 * 1000000LL);
			continue;
		}
		s32 index = -1;
		const Result rc = svcWaitSynchronizationN(&index, events, events[0] ? 2 : 1, false, 200 * 1000000LL);
		if (!camRun.load()) {
			break;
		}
		if (R_DESCRIPTION(rc) == RD_TIMEOUT || R_FAILED(rc)) {
			// No frame for a while: restart the port (it happens after a sleep / lid close too).
			if (++timeouts >= 5) {
				timeouts = 0;
				if (events[1]) {
					svcCloseHandle(events[1]);
					events[1] = 0;
				}
				CAMU_StopCapture(PORT_CAM1);
				CAMU_ClearBuffer(PORT_CAM1);
				CAMU_StartCapture(PORT_CAM1);
				camRestarts++;
			}
			continue;
		}
		timeouts = 0;
		if (events[0] && index == 0) {
			// Overrun: the transfer is lost; clear the port and capture again.
			if (events[1]) {
				svcCloseHandle(events[1]);
				events[1] = 0;
			}
			CAMU_ClearBuffer(PORT_CAM1);
			CAMU_StartCapture(PORT_CAM1);
			camRestarts++;
			continue;
		}
		// A frame is complete: re-arm first, then convert (the next frame lands in camBuf meanwhile,
		// so keep a copy).
		svcCloseHandle(events[1]);
		events[1] = 0;
		if (camSaving.load() == 1) {
			continue; // freeze the preview on the photo being saved
		}
		{
			std::lock_guard<std::mutex> lock(camMutex);
			memcpy(camLast, camBuf, frameBytes);
		}
		if (R_FAILED(CAMU_SetReceiving(&events[1], camBuf, PORT_CAM1, frameBytes, (s16)camTransfer))) {
			events[1] = 0;
		}
		std::lock_guard<std::mutex> lock(camMutex);
		for (int y = 0; y < CAM_H; y++) {
			const u16 *row = camLast + y * CAM_W;
			for (int x = 0; x < CAM_W; x++) {
				const int sx = camInner ? CAM_W - 1 - x : x; // the front camera works as a mirror
				camTiled[tileIndex(x, y, 1024)] = row[sx];
			}
		}
		camNewFrame = true;
		Utils::requestRedraw();
	}

	CAMU_StopCapture(PORT_CAM1);
	if (events[1]) {
		svcCloseHandle(events[1]);
	}
	if (events[0]) {
		svcCloseHandle(events[0]);
	}
}

void MediaOverlay::stopCamera() {
	if (!camActive) {
		return;
	}
	camRun = false;
	camCaptureThread.join(); // wakes within 200 ms at most
	CAMU_Activate(SELECT_NONE);
	camExit();
	camActive = false;
	if (camRestarts.load() > 0) {
		Logger::log("[Camera] port restarted %d time(s)", camRestarts.load());
	}
}

// Main thread: puts the newest converted frame in the texture.
void MediaOverlay::pumpCamera() {
	if (!camActive || !camNewFrame.exchange(false)) {
		return;
	}
	std::lock_guard<std::mutex> lock(camMutex);
	memcpy(camTex.data, camTiled, 1024 * CAM_H * 2);
	C3D_TexFlush(&camTex);
	camFrame = true;
}

void MediaOverlay::takePhoto() {
	if (!camFrame || camSaving.load() == 1) {
		return;
	}
	if (!camRgb) {
		camRgb = (u8 *)malloc(CAM_W * CAM_H * 3);
	}
	if (!camRgb) {
		ScreenManager::getInstance().showToast(TR("media.photo_failed"));
		return;
	}
	std::unique_lock<std::mutex> frameLock(camMutex); // camLast is refreshed by the capture thread
	for (int y = 0; y < CAM_H; y++) {
		for (int x = 0; x < CAM_W; x++) {
			const int sx = camInner ? CAM_W - 1 - x : x;
			const u16 p = camLast[y * CAM_W + sx];
			u8 *o = camRgb + (y * CAM_W + x) * 3;
			o[0] = (u8)(((p >> 11) & 0x1F) * 255 / 31);
			o[1] = (u8)(((p >> 5) & 0x3F) * 255 / 63);
			o[2] = (u8)((p & 0x1F) * 255 / 31);
		}
	}
	frameLock.unlock();
	mkdirs(PHOTO_DIR);
	time_t now = time(nullptr);
	struct tm *lt = localtime(&now);
	char name[64];
	strftime(name, sizeof(name), "IMG_%Y%m%d_%H%M%S.jpg", lt);
	camSavedPath = uniquePath(PHOTO_DIR, name);
	camSaving = 1;
	u8 *rgb = camRgb;
	const std::string path = camSavedPath;
	camThread.start(
	    [this, rgb, path]() {
		    const int ok = stbi_write_jpg(path.c_str(), CAM_W, CAM_H, 3, rgb, 90);
		    camSaving = ok ? 2 : 3;
		    Utils::requestRedraw();
	    },
	    1, 64 * 1024);
}

void MediaOverlay::updateCamera(u32 kDown, u32 kHeld) {
	(void)kHeld;
	pumpCamera();
	const int saving = camSaving.load();
	if (saving == 2) {
		camSaving = 0;
		camThread.join();
		stopCamera();
		const std::string caption = pending.caption;
		pending = SendRequest();
		pending.caption = caption;
		pending.paths = {camSavedPath};
		goToConfirm(Mode::CAMERA);
		return;
	}
	if (saving == 3) {
		camSaving = 0;
		camThread.join();
		ScreenManager::getInstance().showToast(TR("media.photo_failed"));
	}
	if (saving == 1) {
		return;
	}
	bool shoot = (kDown & (KEY_A | KEY_L | KEY_R)) != 0;
	bool flip = (kDown & KEY_X) != 0;
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		if (touched(t, 110, 60, 100, 100)) {
			shoot = true;
		} else if (touched(t, 230, 90, 80, 40)) {
			flip = true;
		} else if (touched(t, 10, 90, 80, 40)) {
			kDown |= KEY_B;
		}
	}
	if (kDown & KEY_B) {
		stopCamera();
		mode = Mode::SOURCE_MENU;
		return;
	}
	if (flip) {
		stopCamera();
		camInner = !camInner;
		if (!startCamera()) {
			ScreenManager::getInstance().showToast(TR("media.camera_failed"));
			mode = Mode::SOURCE_MENU;
		}
		return;
	}
	if (shoot) {
		takePhoto();
	}
}

// ---- player -----------------------------------------------------------------------------------

namespace {
constexpr float BAR_X = 20.0f;
constexpr float BAR_W = 280.0f;
constexpr float BAR_Y = 62.0f;
} // namespace

void MediaOverlay::updatePlayer(u32 kDown, u32 kHeld) {
	using Media::Player;
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		if (touched(t, BAR_X - 6, BAR_Y - 10, BAR_W + 12, 30)) {
			seekDragging = true;
		} else if (touched(t, 20, 104, 84, 40)) {
			kDown |= KEY_LEFT;
		} else if (touched(t, 118, 104, 84, 40)) {
			kDown |= KEY_A;
		} else if (touched(t, 216, 104, 84, 40)) {
			kDown |= KEY_RIGHT;
		} else if (touched(t, 20, 156, 84, 36)) {
			kDown |= KEY_DOWN;
		} else if (touched(t, 216, 156, 84, 36)) {
			kDown |= KEY_UP;
		} else if (touched(t, 10, 198, 145, 16)) {
			kDown |= KEY_X;
		} else if (touched(t, 165, 198, 145, 16)) {
			kDown |= KEY_B;
		}
	}
	if (seekDragging) {
		if (kHeld & KEY_TOUCH) {
			hidTouchRead(&lastTouch);
		} else {
			seekDragging = false;
			const float f = std::clamp((lastTouch.px - BAR_X) / BAR_W, 0.0f, 1.0f);
			if (Player::duration() > 0) {
				Player::seek(f * Player::duration());
			}
		}
	}
	if (kDown & KEY_B) {
		close();
		return;
	}
	if (kDown & KEY_A) {
		if (Player::status() == Media::PlayerStatus::ERROR) {
			openPlayer(current);
			return;
		}
		Player::togglePause();
	}
	if (kDown & KEY_LEFT) {
		Player::seekBy(-10.0f);
	}
	if (kDown & KEY_RIGHT) {
		Player::seekBy(10.0f);
	}
	if (kDown & KEY_L) {
		Player::seekBy(-30.0f);
	}
	if (kDown & KEY_R) {
		Player::seekBy(30.0f);
	}
	if (kDown & KEY_UP) {
		Player::setVolume(Player::volume() + 0.1f);
	}
	if (kDown & KEY_DOWN) {
		Player::setVolume(Player::volume() - 0.1f);
	}
	if (kDown & KEY_X) {
		const std::string cached = Player::cachedFile();
		if (!cached.empty() && Network::fileSize(cached) > 0) {
			mkdirs(DOWNLOAD_DIR);
			const std::string to = uniquePath(DOWNLOAD_DIR, current.filename);
			Network::TransferQueue::getInstance().enqueue([cached, to]() {
				pushToast(copyFile(cached, to) ? Core::I18n::format(TR("media.saved"), to)
				                               : Core::I18n::format(TR("media.download_failed"), "SD"));
			});
		} else {
			downloadAttachment(current);
		}
	}
}

// ---- image viewer -----------------------------------------------------------------------------

void MediaOverlay::updateImage(u32 kDown, u32 kHeld) {
	if (kDown & KEY_B) {
		close();
		return;
	}
	if (kDown & KEY_X) {
		downloadAttachment(current);
	}
	if (kDown & KEY_A) {
		zoom = 1.0f;
		panX = panY = 0.0f;
	}
	if (kDown & (KEY_R | KEY_ZR)) {
		zoom = std::min(zoom * 1.5f, 6.0f);
	}
	if (kDown & (KEY_L | KEY_ZL)) {
		zoom = std::max(zoom / 1.5f, 1.0f);
	}
	const float speed = 6.0f;
	if (kHeld & KEY_DLEFT) {
		panX += speed;
	}
	if (kHeld & KEY_DRIGHT) {
		panX -= speed;
	}
	if (kHeld & KEY_DUP) {
		panY += speed;
	}
	if (kHeld & KEY_DDOWN) {
		panY -= speed;
	}
	circlePosition c;
	hidCircleRead(&c);
	if (std::abs(c.dx) > 15) {
		panX -= c.dx / 20.0f;
	}
	if (std::abs(c.dy) > 15) {
		panY += c.dy / 20.0f;
	}
	if (kHeld & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		if (!(kDown & KEY_TOUCH)) {
			panX += (t.px - lastTouch.px) * 1.5f;
			panY += (t.py - lastTouch.py) * 1.5f;
		}
		lastTouch = t;
	}
	if (kHeld & (KEY_DLEFT | KEY_DRIGHT | KEY_DUP | KEY_DDOWN | KEY_TOUCH) || std::abs(c.dx) > 15 ||
	    std::abs(c.dy) > 15) {
		Utils::requestRedraw();
	}
}

// ---- pins -------------------------------------------------------------------------------------

void MediaOverlay::updatePins(u32 kDown, u32 kHeld) {
	if (pinsState->load() == 1 && pins.empty() && pinsResult) {
		std::lock_guard<std::mutex> lock(*pinsMutex);
		pins = *pinsResult;
		pinsResult->clear();
	}
	if (kDown & KEY_B) {
		close();
		return;
	}
	stepSelection(kDown, kHeld, pinIndex, (int)pins.size(), 4);
	if ((kDown & KEY_A) && pinIndex >= 0 && pinIndex < (int)pins.size()) {
		const std::string id = pins[pinIndex].id;
		close();
		if (onJumpTo) {
			onJumpTo(id);
		}
	}
}

// ---- previews ---------------------------------------------------------------------------------

void MediaOverlay::requestPreview(const std::string &path) {
	if (path != previewWanted) {
		previewWanted = path;
		previewWantedAt = osGetTime();
	}
}

void MediaOverlay::freePreview() {
	if (previewTex) {
		C3D_TexDelete(previewTex);
		free(previewTex);
		previewTex = nullptr;
	}
	previewShown.clear();
	previewWanted.clear();
	previewFailed = false;
}

void MediaOverlay::pumpPreview() {
	// A finished decode becomes a texture on the main thread.
	if (previewReady) {
		std::lock_guard<std::mutex> lock(previewMutex);
		if (previewTex) {
			C3D_TexDelete(previewTex);
			free(previewTex);
			previewTex = nullptr;
		}
		previewFailed = !previewTiled.pixels;
		if (previewTiled.pixels) {
			previewTex = Utils::Image::createTexture(previewTiled);
			previewW = previewTiled.w;
			previewH = previewTiled.h;
			free(previewTiled.pixels);
			previewTiled.pixels = nullptr;
		}
		previewShown = previewDecoding;
		previewReady = false;
		previewBusy = false;
		previewThread.join();
		Utils::requestRedraw();
	}
	if (previewBusy.load() || previewWanted == previewShown) {
		return;
	}
	if (previewWanted.empty()) {
		if (previewTex) {
			C3D_TexDelete(previewTex);
			free(previewTex);
			previewTex = nullptr;
		}
		previewShown.clear();
		previewFailed = false;
		return;
	}
	// Wait until the cursor rests so scrolling through a folder does not decode every photo.
	if (osGetTime() - previewWantedAt < 200) {
		return;
	}
	previewBusy = true;
	previewDecoding = previewWanted;
	const std::string path = previewWanted;
	previewThread.start(
	    [this, path]() {
		    Utils::Image::TiledData tiled;
		    FILE *f = fopen(path.c_str(), "rb");
		    if (f) {
			    fseek(f, 0, SEEK_END);
			    const long size = ftell(f);
			    fseek(f, 0, SEEK_SET);
			    if (size > 0 && size < 12 * 1024 * 1024) {
				    std::vector<unsigned char> data((size_t)size);
				    if (fread(data.data(), 1, data.size(), f) == data.size()) {
					    tiled = Utils::Image::decodeToTiled(data.data(), data.size(), 400, 240);
				    }
			    }
			    fclose(f);
		    }
		    std::lock_guard<std::mutex> lock(previewMutex);
		    previewTiled = tiled;
		    previewReady = true;
		    Utils::requestRedraw();
	    },
	    2, 32 * 1024);
}

void MediaOverlay::drawPreview(float x, float y, float maxW, float maxH) {
	if (!previewTex || previewW <= 0 || previewH <= 0) {
		return;
	}
	const float k = std::min(maxW / previewW, maxH / previewH);
	const float w = previewW * k, h = previewH * k;
	Tex3DS_SubTexture sub = {(u16)previewW, (u16)previewH, 0.0f, 1.0f, (float)previewW / previewTex->width,
	                         1.0f - (float)previewH / previewTex->height};
	C2D_Image img = {previewTex, &sub};
	C2D_DrawImageAt(img, x + (maxW - w) / 2.0f, y + (maxH - h) / 2.0f, 0.6f, nullptr, k, k);
}

// ---- rendering --------------------------------------------------------------------------------

void MediaOverlay::renderTop() {
	if (mode == Mode::PLAYER) {
		Media::Player::frame();
	}
	C2D_DrawRectSolid(0, 0, 0.45f, 400, 240, ScreenManager::colorBackground());
	switch (mode) {
	case Mode::SOURCE_MENU:
		renderSourceTop();
		break;
	case Mode::FILES:
		renderFilesTop();
		break;
	case Mode::CAMERA:
		renderCameraTop();
		break;
	case Mode::CONFIRM:
		renderConfirmTop();
		break;
	case Mode::PLAYER:
		renderPlayerTop();
		break;
	case Mode::IMAGE:
		renderImageTop();
		break;
	case Mode::PINS:
		renderPinsTop();
		break;
	case Mode::NONE:
		break;
	}
}

void MediaOverlay::renderBottom() {
	C2D_DrawRectSolid(0, 0, 0.45f, 320, 240, ScreenManager::colorBackgroundDark());
	switch (mode) {
	case Mode::SOURCE_MENU:
		renderSourceBottom();
		break;
	case Mode::FILES:
		renderFilesBottom();
		break;
	case Mode::CAMERA:
		renderCameraBottom();
		break;
	case Mode::CONFIRM:
		renderConfirmBottom();
		break;
	case Mode::PLAYER:
		renderPlayerBottom();
		break;
	case Mode::IMAGE:
		renderImageBottom();
		break;
	case Mode::PINS:
		renderPinsBottom();
		break;
	case Mode::NONE:
		break;
	}
}

void MediaOverlay::renderSourceTop() {
	drawHeader(TR("media.attach_title"));
	drawCenteredText(80.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(), TR("media.attach_help1"), 400.0f);
	drawCenteredText(100.0f, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(), TR("media.attach_help2"), 400.0f);
	drawCenteredText(130.0f, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(),
	                 Core::I18n::format(TR("media.limit_note"), "10 MB"), 400.0f);
}

void MediaOverlay::renderSourceBottom() {
	drawText(10.0f, 8.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(), TR("media.attach_from"));
	for (int i = 0; i < SOURCE_COUNT; i++) {
		drawButton(20, 36 + i * 34.0f, 280, 30, TR(SOURCES[i].key), i == menuIndex);
	}
	drawButton(20, 36 + SOURCE_COUNT * 34.0f, 280, 30, TR("common.cancel"));
}

void MediaOverlay::renderFilesTop() {
	drawHeader(currentDir);
	const int count = (int)entries.size();
	if (count == 0) {
		drawCenteredText(110.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), TR("media.empty_dir"), 400.0f);
		return;
	}
	const FileEntry &sel = entries[std::clamp(fileIndex, 0, count - 1)];
	if (sel.dir) {
		drawCenteredText(100.0f, 0.6f, 0.55f, 0.55f, ScreenManager::colorText(), fitText(sel.name, 0.55f, 380.0f),
		                 400.0f);
		drawCenteredText(122.0f, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(), TR("media.folder"), 400.0f);
	} else if (previewTex && previewShown == previewWanted && !previewWanted.empty()) {
		drawPreview(0, 28, 400, 186);
	} else {
		const std::string type = Network::guessContentType(sel.name);
		drawCenteredText(90.0f, 0.6f, 0.55f, 0.55f, ScreenManager::colorText(), fitText(sel.name, 0.55f, 380.0f),
		                 400.0f);
		drawCenteredText(112.0f, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(),
		                 type + "  -  " + formatSize(sel.size), 400.0f);
		if (isImageName(sel.name) && previewWanted != previewShown) {
			drawCenteredText(140.0f, 0.6f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), TR("common.loading"),
			                 400.0f);
		}
	}
	// file info strip
	C2D_DrawRectSolid(0, 214, 0.65f, 400, 26, ScreenManager::colorBackgroundDark());
	std::string info = sel.dir ? sel.name : sel.name + "  " + formatSize(sel.size);
	if (!picked.empty()) {
		info = Core::I18n::format(TR("media.picked_count"), std::to_string(picked.size())) + "  |  " + info;
	}
	drawText(8.0f, 219.0f, 0.7f, 0.45f, 0.45f, ScreenManager::colorText(), fitText(info, 0.45f, 384.0f));
}

void MediaOverlay::renderFilesBottom() {
	drawText(8.0f, 6.0f, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(),
	         fitText(Core::I18n::format(TR("media.items"), std::to_string(entries.size())), 0.45f, 300.0f));
	C2D_DrawRectSolid(0, LIST_TOP - 2, 0.55f, 320, 1, ScreenManager::colorSeparator());
	const std::string prefix = currentDir.back() == '/' ? currentDir : currentDir + "/";
	const int first = std::max(0, (int)(fileScroll / ROW_H));
	for (int i = first; i < (int)entries.size(); i++) {
		const float y = LIST_TOP + i * ROW_H - fileScroll;
		if (y > LIST_BOTTOM) {
			break;
		}
		const FileEntry &e = entries[i];
		const bool isSel = i == fileIndex;
		const bool isPicked = !e.dir && picked.count(prefix + e.name);
		if (isSel) {
			drawRoundedRect(4, y + 1, 0.5f, 312, ROW_H - 2, 6.0f, ScreenManager::colorSelection());
		}
		const u32 color = isSel ? ScreenManager::colorWhite() : ScreenManager::colorText();
		// marker: folder / media / picked
		if (e.dir) {
			C2D_DrawRectSolid(10, y + 8, 0.6f, 12, 9, color);
			C2D_DrawRectSolid(10, y + 6, 0.6f, 6, 3, color);
		} else if (isPicked) {
			drawRoundedRect(9, y + 5, 0.6f, 14, 14, 4.0f, ScreenManager::colorSuccess());
		} else {
			C2D_DrawRectSolid(12, y + 5, 0.6f, 9, 13, isMediaName(e.name) || isImageName(e.name)
			                                                 ? ScreenManager::colorAccent()
			                                                 : ScreenManager::colorTextMuted());
		}
		const std::string size = e.dir ? "" : formatSize(e.size);
		const float sizeW = size.empty() ? 0.0f : measureText(size, 0.4f, 0.4f);
		drawText(30.0f, y + 4.0f, 0.6f, 0.45f, 0.45f, color, fitText(e.name, 0.45f, 270.0f - sizeW));
		if (!size.empty()) {
			drawText(310.0f - sizeW, y + 6.0f, 0.6f, 0.4f, 0.4f,
			         isSel ? ScreenManager::colorWhite() : ScreenManager::colorTextMuted(), size);
		}
	}
	const float maxScroll = std::max(0.0f, entries.size() * ROW_H - (LIST_BOTTOM - LIST_TOP));
	drawScrollbar(maxScroll, fileScroll, LIST_TOP, LIST_BOTTOM - LIST_TOP);
	std::string hints = " " + TR("common.back") + "    " + TR("media.pick");
	if (!picked.empty()) {
		hints += "    " + TR("media.send_picked");
	} else {
		hints += "    " + TR("common.select");
	}
	drawHints(hints);
}

void MediaOverlay::renderCameraTop() {
	if (camTexOk && camFrame) {
		Tex3DS_SubTexture sub = {(u16)CAM_W, (u16)CAM_H, 0.0f, 1.0f, (float)CAM_W / 1024.0f,
		                         1.0f - (float)CAM_H / 512.0f};
		C2D_Image img = {&camTex, &sub};
		const float k = 240.0f / CAM_H;
		C2D_DrawImageAt(img, (400.0f - CAM_W * k) / 2.0f, 0, 0.5f, nullptr, k, k);
	} else {
		drawCenteredText(110.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), TR("common.loading"), 400.0f);
	}
	if (camSaving.load() == 1) {
		C2D_DrawRectSolid(0, 100, 0.7f, 400, 40, ScreenManager::colorOverlay());
		drawCenteredText(112.0f, 0.75f, 0.5f, 0.5f, ScreenManager::colorWhite(), TR("media.saving_photo"), 400.0f);
	}
}

void MediaOverlay::renderCameraBottom() {
	drawText(10.0f, 8.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(),
	         camInner ? TR("media.camera_front") : TR("media.camera_back"));
	// shutter
	drawRoundedRect(110, 60, 0.6f, 100, 100, 50.0f, ScreenManager::colorWhite());
	drawRoundedRect(118, 68, 0.62f, 84, 84, 42.0f, ScreenManager::colorAccent());
	drawButton(10, 90, 80, 40, TR("common.back"));
	drawButton(230, 90, 80, 40, TR("media.flip"));
	drawHints(" " + TR("media.take_photo") + "    " + TR("media.flip") + "    " + TR("common.back"));
}

void MediaOverlay::renderConfirmTop() {
	drawHeader(TR("media.confirm_title"));
	if (previewTex && !pending.paths.empty() && previewShown == pending.paths.front()) {
		drawPreview(0, 28, 400, 150);
	}
	uint64_t total = 0;
	for (const auto &p : pending.paths) {
		total += Network::fileSize(p);
	}
	float y = previewTex ? 182.0f : 50.0f;
	if (!previewTex) {
		for (size_t i = 0; i < pending.paths.size() && i < 8; i++) {
			const std::string name = Network::baseName(pending.paths[i]);
			drawText(14.0f, y, 0.6f, 0.45f, 0.45f, ScreenManager::colorText(),
			         fitText(name + "  (" + formatSize(Network::fileSize(pending.paths[i])) + ")", 0.45f, 370.0f));
			y += 16.0f;
		}
		y += 6.0f;
	}
	std::string summary = Core::I18n::format(TR("media.total"), std::to_string(pending.paths.size()), formatSize(total));
	drawText(14.0f, y, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(), summary);
	if (total > FREE_UPLOAD_LIMIT) {
		drawText(14.0f, y + 16.0f, 0.6f, 0.42f, 0.42f, ScreenManager::colorError(),
		         fitText(TR("media.too_big_warning"), 0.42f, 372.0f));
	}
}

void MediaOverlay::renderConfirmBottom() {
	drawText(10.0f, 8.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(), TR("media.confirm_title"));
	const std::string caption = pending.caption.empty() ? TR("media.add_caption")
	                                                    : TR("media.caption") + ": " + singleLine(pending.caption);
	const std::string spoiler = TR("media.spoiler") + ": " + (pending.spoiler ? TR("common.yes") : TR("common.no"));
	const std::string labels[4] = {TR("common.send"), caption, spoiler, TR("common.cancel")};
	for (int i = 0; i < 4; i++) {
		drawButton(20, 60 + i * 36.0f, 280, 32, labels[i], i == confirmIndex);
	}
	drawHints(" " + TR("common.select") + "    " + TR("media.caption") + "    " +
	          TR("common.back"));
}

void MediaOverlay::renderPlayerTop() {
	using Media::Player;
	using Media::PlayerStatus;
	C2D_DrawRectSolid(0, 0, 0.46f, 400, 240, C2D_Color32(0, 0, 0, 255));
	const C2D_Image *img = Player::image();
	if (img) {
		const float w = img->subtex->width, h = img->subtex->height;
		const float k = std::min(400.0f / w, 240.0f / h);
		C2D_DrawImageAt(*img, (400.0f - w * k) / 2.0f, (240.0f - h * k) / 2.0f, 0.5f, nullptr, k, k);
	} else if (!Player::hasVideo() && Player::hasAudio()) {
		// audio only: a simple level meter driven by the position
		drawCenteredText(70.0f, 0.6f, 0.6f, 0.6f, C2D_Color32(255, 255, 255, 255),
		                 fitText(current.filename, 0.6f, 380.0f), 400.0f);
		const float pos = Player::position();
		const bool playing = Player::status() == PlayerStatus::PLAYING;
		for (int i = 0; i < 24; i++) {
			const float hgt =
			    playing ? 10.0f + 30.0f * std::fabs(std::sin(pos * 6.0f + i * 0.7f) * std::cos(pos * 2.3f + i))
			            : 6.0f;
			C2D_DrawRectSolid(80.0f + i * 10.0f, 150.0f - hgt, 0.55f, 6.0f, hgt * 2.0f,
			                  ScreenManager::colorAccent());
		}
	}

	std::string status;
	switch (Player::status()) {
	case PlayerStatus::DOWNLOADING: {
		const int pc = Player::downloadPercent();
		status = pc >= 0 ? Core::I18n::format(TR("media.downloading_pc"), std::to_string(pc))
		                 : TR("media.downloading_short");
		if (pc >= 0) {
			C2D_DrawRectSolid(100, 132, 0.7f, 200, 6, ScreenManager::colorBackgroundLight());
			C2D_DrawRectSolid(100, 132, 0.71f, 2.0f * pc, 6, ScreenManager::colorAccent());
		}
		break;
	}
	case PlayerStatus::LOADING: {
		// Playback starts while the file downloads: how much of it is on the SD card.
		const int pc = Player::downloadPercent();
		status = pc >= 0 && pc < 100 ? TR("common.loading") + " " + std::to_string(pc) + "%" : TR("common.loading");
		break;
	}
	case PlayerStatus::ERROR:
		status = Player::error();
		break;
	case PlayerStatus::ENDED:
		status = TR("media.ended");
		break;
	default:
		if (Player::buffering()) {
			status = TR("common.loading");
		}
		break;
	}
	if (!status.empty()) {
		const float w = std::min(380.0f, measureText(status, 0.5f, 0.5f) + 20.0f);
		drawRoundedRect((400.0f - w) / 2.0f, 104, 0.68f, w, 24, 8.0f, C2D_Color32(0, 0, 0, 180));
		drawCenteredText(108.0f, 0.72f, 0.5f, 0.5f, C2D_Color32(255, 255, 255, 255), fitText(status, 0.5f, 370.0f),
		                 400.0f);
	}
}

void MediaOverlay::renderPlayerBottom() {
	using Media::Player;
	using Media::PlayerStatus;
	drawText(10.0f, 8.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(), fitText(current.filename, 0.5f, 300.0f));
	std::string info = current.size > 0 ? formatSize((uint64_t)current.size) : "";
	if (Player::videoWidth() > 0) {
		info += (info.empty() ? "" : "  -  ") + std::to_string(Player::videoWidth()) + "x" +
		        std::to_string(Player::videoHeight());
	}
	if (!Player::soundAvailable()) {
		info += (info.empty() ? "" : "  -  ") + TR("media.no_sound");
	}
	if (!Player::notice().empty()) {
		// Above 360p only key frames are decoded: say so, it is not a freeze.
		info += (info.empty() ? "" : "  -  ") + TR("media.keyframes_only");
	}
	drawText(10.0f, 28.0f, 0.6f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), fitText(info, 0.4f, 300.0f));

	const float dur = Player::duration();
	float pos = Player::position();
	if (seekDragging && dur > 0) {
		pos = std::clamp((lastTouch.px - BAR_X) / BAR_W, 0.0f, 1.0f) * dur;
	}
	const float f = dur > 0 ? std::clamp(pos / dur, 0.0f, 1.0f) : 0.0f;
	drawRoundedRect(BAR_X, BAR_Y, 0.6f, BAR_W, 8, 4.0f, ScreenManager::colorBackgroundLight());
	const int downloaded = Player::downloadPercent();
	if (downloaded > 0 && downloaded < 100) {
		// what is downloaded so far, under the position
		C2D_DrawRectSolid(BAR_X + 2, BAR_Y + 3, 0.605f, (BAR_W - 4) * downloaded / 100.0f, 2,
		                  ScreenManager::colorTextMuted());
	}
	if (f > 0) {
		drawRoundedRect(BAR_X, BAR_Y, 0.61f, std::max(8.0f, BAR_W * f), 8, 4.0f, ScreenManager::colorAccent());
	}
	drawRoundedRect(BAR_X + BAR_W * f - 7, BAR_Y - 3, 0.62f, 14, 14, 7.0f, ScreenManager::colorWhite());
	drawText(BAR_X, BAR_Y + 14, 0.6f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), formatTime(pos));
	const std::string durText = dur > 0 ? formatTime(dur) : "--:--";
	drawText(BAR_X + BAR_W - measureText(durText, 0.4f, 0.4f), BAR_Y + 14, 0.6f, 0.4f, 0.4f,
	         ScreenManager::colorTextMuted(), durText);

	drawButton(20, 104, 84, 40, "-10s");
	const bool playing = Player::status() == PlayerStatus::PLAYING;
	drawRoundedRect(118, 104, 0.6f, 84, 40, 8.0f, ScreenManager::colorAccent());
	drawPlayIcon(160, 124, 18, playing, ScreenManager::colorWhite());
	drawButton(216, 104, 84, 40, "+10s");

	drawButton(20, 156, 84, 36, TR("media.volume_down"));
	char vol[16];
	snprintf(vol, sizeof(vol), "%d%%", (int)std::lround(Player::volume() * 100));
	drawCenteredText(166.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(), vol, 320.0f);
	drawButton(216, 156, 84, 36, TR("media.volume_up"));

	drawHints(" " + TR("media.play_pause") + "   " + TR("media.seek") + "   " + TR("media.save") +
	          "   " + TR("common.close"));
}

void MediaOverlay::renderImageTop() {
	C2D_DrawRectSolid(0, 0, 0.46f, 400, 240, C2D_Color32(0, 0, 0, 255));
	const auto info = ImageManager::getInstance().getImageInfo(imageUrl);
	if (!info.tex) {
		if (!info.failed) {
			ImageManager::getInstance().prefetch(imageUrl, current.width, current.height,
			                                     Network::RequestPriority::INTERACTIVE);
		}
		drawCenteredText(110.0f, 0.6f, 0.5f, 0.5f, C2D_Color32(255, 255, 255, 255),
		                 info.failed ? TR("message.image_failed") : TR("common.loading"), 400.0f);
		return;
	}
	const float w = info.originalW, h = info.originalH;
	const float k = std::min(400.0f / w, 240.0f / h) * zoom;
	const float dw = w * k, dh = h * k;
	// keep the picture on screen
	const float maxPanX = std::max(0.0f, (dw - 400.0f) / 2.0f);
	const float maxPanY = std::max(0.0f, (dh - 240.0f) / 2.0f);
	panX = std::clamp(panX, -maxPanX, maxPanX);
	panY = std::clamp(panY, -maxPanY, maxPanY);
	Tex3DS_SubTexture sub = {(u16)info.originalW, (u16)info.originalH, 0.0f, 1.0f,
	                         (float)info.originalW / info.tex->width,
	                         1.0f - (float)info.originalH / info.tex->height};
	C2D_Image img = {info.tex, &sub};
	C2D_DrawImageAt(img, (400.0f - dw) / 2.0f + panX, (240.0f - dh) / 2.0f + panY, 0.5f, nullptr, k, k);
	ImageManager::getInstance().markDrawn(info.animation);
}

void MediaOverlay::renderImageBottom() {
	drawText(10.0f, 8.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(), fitText(current.filename, 0.5f, 300.0f));
	std::string info;
	if (current.width > 0) {
		info = std::to_string(current.width) + "x" + std::to_string(current.height);
	}
	if (current.size > 0) {
		info += (info.empty() ? "" : "  -  ") + formatSize((uint64_t)current.size);
	}
	char z[24];
	snprintf(z, sizeof(z), "%d%%", (int)std::lround(zoom * 100));
	info += (info.empty() ? "" : "  -  ") + std::string("zoom ") + z;
	drawText(10.0f, 28.0f, 0.6f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), info);
	drawCenteredText(90.0f, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(), TR("media.image_help1"), 320.0f);
	drawCenteredText(110.0f, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(), TR("media.image_help2"), 320.0f);
	drawHints(" " + TR("media.zoom") + "   " + TR("media.reset") + "   " + TR("media.save") +
	          "   " + TR("common.close"));
}

void MediaOverlay::renderPinsTop() {
	drawHeader(TR("media.pins_title"));
	if (pinsState->load() == 0) {
		drawCenteredText(110.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), TR("common.loading"), 400.0f);
		return;
	}
	if (pins.empty()) {
		drawCenteredText(110.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), TR("media.no_pins"), 400.0f);
		return;
	}
	constexpr float H = 46.0f;
	const int perPage = 4;
	const int first = std::max(0, std::min(pinIndex - 1, (int)pins.size() - perPage));
	for (int i = first; i < (int)pins.size() && i < first + perPage; i++) {
		const float y = 32.0f + (i - first) * (H + 4.0f);
		const Discord::Message &m = pins[i];
		const bool sel = i == pinIndex;
		drawRoundedRect(8, y, 0.5f, 384, H, 8.0f,
		                sel ? ScreenManager::colorSelection() : ScreenManager::colorBackgroundLight());
		const u32 color = sel ? ScreenManager::colorWhite() : ScreenManager::colorText();
		const std::string author = m.author.global_name.empty() ? m.author.username : m.author.global_name;
		drawText(16.0f, y + 4.0f, 0.6f, 0.45f, 0.45f, color, fitText(author, 0.45f, 360.0f));
		std::string text = singleLine(m.content);
		if (text.empty() && !m.attachments.empty()) {
			text = Core::I18n::format(TR("message.file"), m.attachments.front().filename);
		}
		drawText(16.0f, y + 22.0f, 0.6f, 0.42f, 0.42f,
		         sel ? ScreenManager::colorWhite() : ScreenManager::colorTextMuted(), fitText(text, 0.42f, 368.0f));
	}
}

void MediaOverlay::renderPinsBottom() {
	drawText(10.0f, 8.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(), TR("media.pins_title"));
	if (pinsState->load() == 1) {
		drawText(10.0f, 30.0f, 0.6f, 0.42f, 0.42f, ScreenManager::colorTextMuted(),
		         Core::I18n::format(TR("media.items"), std::to_string(pins.size())));
	}
	drawHints(" " + TR("media.jump") + "    " + TR("common.close"));
}

} // namespace UI
