#include "ui/image_manager.h"
#include "log.h"
#include "media/mem_video.h"
#include "network/network_manager.h"
#include "utils/apng_decoder.h"
#include "utils/gif_decoder.h"
#include "utils/image_utils.h"
#include "utils/lottie_player.h"
#include "utils/redraw.h"
#include "utils/system_utils.h"

#include <algorithm>
#include <cstring>

namespace UI {

namespace {

constexpr size_t ANIMATION_STACK = 8 * 1024;
constexpr size_t LOTTIE_STACK = 128 * 1024; // also decodes the looping video clips (FFmpeg needs a roomy stack)
constexpr s64 ANIMATION_POLL_NS = 16 * 1000000LL;

// GIFs often run faster than the screen is worth redrawing for. Frames are
// still decoded on time, so playback speed does not change.
int minFrameMs() {
	static const int ms = Utils::System::isNew3DS() ? 33 : 66;
	return ms;
}

bool isDiscordMedia(const std::string &url) {
	return url.find("cdn.discordapp.com") != std::string::npos ||
	       url.find("media.discordapp.net") != std::string::npos || url.find("images-ext-") != std::string::npos;
}

bool isEmoji(const std::string &url) { return url.find("/emojis/") != std::string::npos; }

} // namespace

struct ImageManager::Animation {
	explicit Animation(std::unique_ptr<Utils::Gif::Decoder> decoder) : gif(std::move(decoder)) {}
	explicit Animation(std::unique_ptr<Utils::Apng::Decoder> decoder) : apng(std::move(decoder)) {}
	explicit Animation(std::unique_ptr<Utils::Lottie::Player> player) : lottie(std::move(player)) {}
	explicit Animation(std::unique_ptr<Utils::MemVideo::Decoder> clip) : mem(std::move(clip)) {}
	~Animation() {
		if (lottie) {
			ImageManager::getInstance().retire(std::move(lottie));
		}
		if (mem) {
			ImageManager::getInstance().retire(std::move(mem));
		}
	}

	int next() {
		if (lottie) {
			return lottie->next(minFrameMs());
		}
		int shownMs = 0;
		do {
			shownMs += mem ? mem->next() : gif ? gif->next() : apng->next();
		} while (shownMs < minFrameMs());
		return shownMs;
	}

	const void *pixels() const {
		return lottie ? lottie->pixels() : mem ? mem->pixels() : gif ? gif->pixels() : apng->pixels();
	}
	size_t pixelBytes() const {
		return lottie ? lottie->pixelBytes() : mem ? mem->pixelBytes() : gif ? gif->pixelBytes() : apng->pixelBytes();
	}
	size_t memoryBytes() const {
		return lottie ? lottie->memoryBytes()
		              : mem ? mem->memoryBytes() : gif ? gif->memoryBytes() : apng->memoryBytes();
	}
	// Lottie and video clips are advanced by the roomy-stack thread, the light ones (GIF, APNG) by the other.
	bool heavy() const { return lottie != nullptr || mem != nullptr; }

	std::unique_ptr<Utils::Gif::Decoder> gif;
	std::unique_ptr<Utils::Apng::Decoder> apng;
	std::unique_ptr<Utils::Lottie::Player> lottie;
	std::unique_ptr<Utils::MemVideo::Decoder> mem;
	C3D_Tex *tex = nullptr;
	u64 dueAt = 0;
	std::atomic<bool> frameReady{false};
	std::atomic<bool> drawn{false};
};

ImageManager &ImageManager::getInstance() {
	static ImageManager instance;
	return instance;
}

size_t ImageManager::getCacheBudget() {
	static const size_t budget =
	    Utils::System::linearHeapSize() >= 32 * 1024 * 1024 ? 12 * 1024 * 1024 : 8 * 1024 * 1024;
	return budget;
}

ImageManager::~ImageManager() {
	shutdown();
	clear();
}

void ImageManager::init() {
	if (!decoderThread.joinable()) {
		stopDecoder = false;
		decoderThread.start([this] { decoderWorker(); }, 3, 32 * 1024, true);
	}
	if (!animationThread.joinable()) {
		stopAnimation = false;
		animationThread.start([this] { animationWorker(false); }, 3, ANIMATION_STACK, true);
		// Below the decoder, so a long parse or render never holds up image loading.
		lottieThread.start([this] { animationWorker(true); }, 4, LOTTIE_STACK, true);
	}
}

void ImageManager::shutdown() {
	{
		std::lock_guard<std::mutex> lock(decodeMutex);
		stopDecoder = true;
	}
	decodeCv.notify_all();
	pendingCv.notify_all();
	if (decoderThread.joinable()) {
		decoderThread.join();
	}
	{
		std::lock_guard<std::mutex> lock(decodeMutex);
		jobQueue.clear();
	}
	{
		std::lock_guard<std::mutex> lock(animationMutex);
		stopAnimation = true;
		lottieLoads.clear();
	}
	animationCv.notify_all();
	lottieCv.notify_all();
	if (animationThread.joinable()) {
		animationThread.join();
	}
	if (lottieThread.joinable()) {
		lottieThread.join();
	}

	clear();
}

void ImageManager::clear() {
	std::lock_guard<std::mutex> lock(cacheMutex);
	for (auto &pair : textureCache) {
		releaseTexture(pair.second);
	}
	textureCache.clear();
	lruList.clear();
	fetchingUrls.clear();
	stillFallback.clear();
	gifSizes.clear();
	freePendingLocked();
	currentCacheBytes = 0;
	{
		std::lock_guard<std::mutex> lock(decodeMutex);
		decodeQueue.clear();
	}
	currentSessionId++;
}

void ImageManager::releaseTexture(const ImageInfo &info) {
	if (info.animation) {
		std::lock_guard<std::mutex> lock(animationMutex);
		animations.erase(std::remove(animations.begin(), animations.end(), info.animation), animations.end());
	}
	if (info.tex) {
		C3D_TexDelete(info.tex);
		free(info.tex);
	}
}

void ImageManager::freePendingLocked() {
	for (auto &pending : pendingTextures) {
		if (pending.tiled.pixels) {
			free(pending.tiled.pixels);
			pending.tiled.pixels = nullptr;
		}
	}
	pendingTextures.clear();
	pendingCv.notify_all();
}

void ImageManager::touchImage(const std::string &url) {
	if (url.find("http") != 0) {
		return; // Don't LRU local images
	}

	lruList.remove(url);
	lruList.push_front(url);
}

void ImageManager::evictOldest() {
	if (lruList.empty()) {
		return;
	}

	std::string url = lruList.back();
	lruList.pop_back();

	auto it = textureCache.find(url);
	if (it != textureCache.end()) {
		currentCacheBytes -= it->second.vramSize;
		releaseTexture(it->second);
		textureCache.erase(it);
	}
}

void ImageManager::clearFailed(const std::string &url) {
	std::lock_guard<std::mutex> lock(cacheMutex);
	auto it = textureCache.find(url);
	if (it != textureCache.end() && it->second.failed) {
		textureCache.erase(it);
		lruList.remove(url);
	}
	fetchingUrls.erase(url);
}

void ImageManager::clearRemote() {
	std::lock_guard<std::mutex> lock(cacheMutex);
	for (auto it = textureCache.begin(); it != textureCache.end();) {
		if (it->first.find("http") == 0) {
			currentCacheBytes -= it->second.vramSize;
			releaseTexture(it->second);
			it = textureCache.erase(it);
		} else {
			++it;
		}
	}
	lruList.clear();
	fetchingUrls.clear();
	gifSizes.clear();
	freePendingLocked();
	{
		std::lock_guard<std::mutex> lock2(decodeMutex);
		decodeQueue.clear();
	}
	currentSessionId++;
}

size_t ImageManager::getCacheBytes() {
	std::lock_guard<std::mutex> lock(cacheMutex);
	return currentCacheBytes;
}

size_t ImageManager::getCacheCount() {
	std::lock_guard<std::mutex> lock(cacheMutex);
	return textureCache.size();
}

C3D_Tex *ImageManager::getImage(const std::string &url) {
	if (url.empty()) {
		return nullptr;
	}

	{
		std::lock_guard<std::mutex> lock(cacheMutex);
		if (textureCache.find(url) != textureCache.end()) {
			touchImage(url);
			return textureCache[url].tex;
		}
	}

	prefetch(url);
	return nullptr;
}

ImageManager::ImageInfo ImageManager::getImageInfo(std::string_view url) {
	std::lock_guard<std::mutex> lock(cacheMutex);
	auto it = textureCache.find(url);
	if (it != textureCache.end()) {
		touchImage(it->first);
		return it->second;
	}
	return ImageInfo();
}

size_t ImageManager::knownSize(const std::string &url) {
	std::lock_guard<std::mutex> lock(cacheMutex);
	const auto it = gifSizes.find(Utils::Gif::stripStill(url));
	return it == gifSizes.end() ? 0 : it->second;
}

C3D_Tex *ImageManager::getLocalImage(std::string_view path, bool noResize) {
	if (path.empty()) {
		return nullptr;
	}

	{
		std::lock_guard<std::mutex> lock(cacheMutex);
		auto it = textureCache.find(path);
		if (it != textureCache.end()) {
			return it->second.tex;
		}
	}

	std::string pathStr(path);
	Logger::log("[Image] Loading local: %s", pathStr.c_str());

	FILE *f = fopen(pathStr.c_str(), "rb");
	if (!f) {
		Logger::log("[Image] Failed to open local file: %s", pathStr.c_str());
		return nullptr;
	}

	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);

	if (size <= 0) {
		fclose(f);
		return nullptr;
	}

	std::vector<unsigned char> data(size);
	fread(data.data(), 1, size, f);
	fclose(f);

	int outW = 0, outH = 0;

	C3D_Tex *tex = Utils::Image::loadTextureFromMemory((const unsigned char *)data.data(), size, outW, outH, noResize);
	if (tex) {
		ImageInfo info;
		info.tex = tex;
		info.originalW = outW;
		info.originalH = outH;
		std::lock_guard<std::mutex> lock(cacheMutex);
		textureCache[pathStr] = info;
		return tex;
	}

	return nullptr;
}

void ImageManager::prefetch(const std::string &url, int origW, int origH, Network::RequestPriority priority) {
	if (url.empty()) {
		return;
	}
	bool animated;
	{
		std::lock_guard<std::mutex> lock(cacheMutex);
		auto it = textureCache.find(url);
		if (it != textureCache.end()) {
			if (!it->second.failed) {
				return;
			}
			textureCache.erase(it);
		}
		if (fetchingUrls.find(url) != fetchingUrls.end()) {
			return;
		}

		fetchingUrls.insert(url);
		animated =
		    !stillFallback.count(url) && (Utils::Gif::hasGifPath(url) || url.find("format=gif") != std::string::npos);
	}

	if (Utils::Gif::isStillUrl(url)) {
		prefetchGifHead(url, origW, origH, priority);
		return;
	}
	if (Utils::Gif::isAnimUrl(url)) {
		prefetchClip(url, priority);
		return;
	}

	const bool lottie = Utils::Lottie::hasLottiePath(url);
	const int animatedDim = std::max(origW, origH) > 0 ? std::min(std::max(origW, origH), Utils::Image::maxAnimatedDim())
	                                                  : Utils::Image::maxAnimatedDim();
	std::string optimizedUrl = url;

	// media.discordapp.net answers 400 for Lottie stickers.
	if (!lottie && optimizedUrl.find("cdn.discordapp.com") != std::string::npos) {
		size_t pos = optimizedUrl.find("cdn.discordapp.com");
		optimizedUrl.replace(pos, 18, "media.discordapp.net");
	}

	if (optimizedUrl.find("media.discordapp.net") != std::string::npos ||
	    optimizedUrl.find("images-ext-") != std::string::npos) {
		int targetW = animated ? Utils::Image::maxAnimatedDim() : Utils::Image::maxRemoteDim();
		int targetH = targetW;
		if (origW > 0 && origH > 0) {
			if (origW > targetW || origH > targetH) {
				if (origW > origH) {
					targetH = (targetW * origH) / origW;
				} else {
					targetW = (targetH * origW) / origH;
				}
			} else {
				targetW = origW;
				targetH = origH;
			}
		}

		bool hasParams = (optimizedUrl.find("?") != std::string::npos);
		std::string separator = hasParams ? "&" : "?";

		if (optimizedUrl.find("avatars/") != std::string::npos || optimizedUrl.find("icons/") != std::string::npos ||
		    optimizedUrl.find("banners/") != std::string::npos || optimizedUrl.find("splashes/") != std::string::npos ||
		    optimizedUrl.find("app-icons/") != std::string::npos) {
			int p2size = 64;
			if (std::max(targetW, targetH) > 64) {
				p2size = 128;
			}
			if (std::max(targetW, targetH) > 128) {
				p2size = 256;
			}

			if (optimizedUrl.find("size=") == std::string::npos) {
				optimizedUrl += separator + "size=" + std::to_string(p2size);
				separator = "&";
			}
			if (optimizedUrl.find("format=") == std::string::npos) {
				optimizedUrl += separator + "format=jpeg";
			}
		} else {
			if (optimizedUrl.find("width=") == std::string::npos) {
				optimizedUrl += separator + "width=" + std::to_string(targetW) + "&height=" + std::to_string(targetH);
				separator = "&";
			}
			if (!animated && optimizedUrl.find("format=") == std::string::npos) {
				optimizedUrl += separator + "format=jpeg";
			}
		}
	}

	int sessionId = currentSessionId;
	Network::NetworkManager::getInstance().enqueue(
	    optimizedUrl, "GET", "", priority, [this, url, sessionId, priority, animatedDim](Network::HttpResponse &resp) {
		    if (currentSessionId != sessionId) {
			    return;
		    }

		    if (resp.success && resp.statusCode == 200 && !resp.body.empty()) {
			    DecodeRequest req;
			    req.url = url;
			    req.body = std::move(resp.body);
			    req.sessionId = sessionId;
			    req.priority = priority;
			    req.animatedDim = animatedDim;

			    // TLS handshakes can hold the decoder's core for seconds, and an emoji frame is cheap.
			    if (isEmoji(url)) {
				    decode(req);
				    return;
			    }

			    std::lock_guard<std::mutex> lock(decodeMutex);
			    decodeQueue.push_back(std::move(req));
			    decodeCv.notify_one();
		    } else {
			    Logger::log("[Image] Fetch failed for %s. Status: %d, Body size: %zu", url.c_str(), resp.statusCode,
			                resp.body.size());
			    if (retryAsStill(url, priority)) {
				    return;
			    }
			    std::lock_guard<std::mutex> lock(cacheMutex);
			    ImageInfo info;
			    info.failed = true;
			    textureCache[url] = info;
			    fetchingUrls.erase(url);
		    }
	    });
}

// The first frame of a big GIF: only the start of the file is fetched (a Range request; Klipy's CDN answers 206
// with the whole size in Content-Range) and its first frame is decoded. The size stays known (knownSize) so the
// picker can tell whether the GIF is worth downloading whole.
void ImageManager::prefetchGifHead(const std::string &key, int origW, int origH, Network::RequestPriority priority) {
	const std::string source = Utils::Gif::stripStill(key);
	const size_t bytes = Utils::Gif::headBytes(origW, origH);
	const int sessionId = currentSessionId;
	Network::NetworkManager::getInstance().enqueue(
	    source, "GET", "", priority,
	    [this, key, source, sessionId, priority](Network::HttpResponse &resp) {
		    if (currentSessionId != sessionId) {
			    return;
		    }
		    if (resp.success && (resp.statusCode == 200 || resp.statusCode == 206) && !resp.body.empty()) {
			    {
				    std::lock_guard<std::mutex> lock(cacheMutex);
				    gifSizes[source] = resp.totalSize > 0 ? resp.totalSize : resp.body.size();
			    }
			    DecodeRequest req;
			    req.url = key;
			    req.body = std::move(resp.body);
			    req.sessionId = sessionId;
			    req.priority = priority;
			    req.animatedDim = 0;
			    req.still = true;
			    std::lock_guard<std::mutex> lock(decodeMutex);
			    decodeQueue.push_back(std::move(req));
			    decodeCv.notify_one();
		    } else {
			    Logger::log("[Image] GIF start failed for %s. Status: %d", source.c_str(), (int)resp.statusCode);
			    std::lock_guard<std::mutex> lock(cacheMutex);
			    ImageInfo info;
			    info.failed = true;
			    textureCache[key] = info;
			    fetchingUrls.erase(key);
		    }
	    },
	    {{"Range", "bytes=0-" + std::to_string(bytes - 1)}});
}

// A looping clip (a gifv embed's MP4): fetched as it is, whatever the host (no resizing parameters, no JPEG
// still), and decoded like a GIF by loadVideo.
void ImageManager::prefetchClip(const std::string &key, Network::RequestPriority priority) {
	const std::string source = Utils::Gif::stripAnim(key);
	const int sessionId = currentSessionId;
	Network::NetworkManager::getInstance().enqueue(
	    source, "GET", "", priority, [this, key, sessionId, priority](Network::HttpResponse &resp) {
		    if (currentSessionId != sessionId) {
			    return;
		    }
		    // Asked with a Range of the allowed size: a bigger file comes back cut, with its real size in totalSize.
		    const bool tooBig = resp.totalSize > Utils::Image::maxAnimatedBytes();
		    if (resp.success && (resp.statusCode == 200 || resp.statusCode == 206) && !resp.body.empty() && !tooBig &&
		        resp.body.size() <= Utils::Image::maxAnimatedBytes()) {
			    DecodeRequest req;
			    req.url = key;
			    req.body = std::move(resp.body);
			    req.sessionId = sessionId;
			    req.priority = priority;
			    std::lock_guard<std::mutex> lock(decodeMutex);
			    decodeQueue.push_back(std::move(req));
			    decodeCv.notify_one();
		    } else {
			    Logger::log("[Image] clip failed: %s (status %d, %zu bytes of %zu)",
			                resp.success ? "too big or empty" : "fetch", (int)resp.statusCode, resp.body.size(),
			                resp.totalSize);
			    std::lock_guard<std::mutex> lock(cacheMutex);
			    ImageInfo info;
			    info.failed = true;
			    textureCache[key] = info;
			    fetchingUrls.erase(key);
		    }
	    },
	    {{"Range", "bytes=0-" + std::to_string(Utils::Image::maxAnimatedBytes())}});
}

bool ImageManager::retryAsStill(const std::string &url, Network::RequestPriority priority) {
	// A JPEG would lose an emoji's transparency, and EmojiManager falls back to its PNG instead.
	if (!isDiscordMedia(url) || !Utils::Gif::hasGifPath(url) || isEmoji(url)) {
		return false;
	}
	{
		std::lock_guard<std::mutex> lock(cacheMutex);
		if (!stillFallback.insert(url).second) {
			return false;
		}
		fetchingUrls.erase(url);
	}
	prefetch(url, 0, 0, priority);
	return true;
}

std::shared_ptr<ImageManager::Animation> ImageManager::decodeGif(std::string body, Utils::Image::TiledData &tiled,
                                                                  bool headOnly) {
	const size_t bodySize = body.size();
	const bool tooLarge = headOnly || body.size() > Utils::Image::maxAnimatedBytes();
	// A still (the start of a GIF) is a thumbnail: no need for the full animated size.
	const int maxDim = headOnly ? std::min(Utils::Image::maxAnimatedDim(), 192) : Utils::Image::maxAnimatedDim();
	auto animation = std::make_shared<Animation>(std::make_unique<Utils::Gif::Decoder>(std::move(body), maxDim));
	if (!animation->gif->valid()) {
		Logger::log("[Image] GIF not decodable (%zu bytes)", bodySize);
		return nullptr;
	}

	const int delayMs = animation->gif->next();
	tiled = animation->gif->copyPixels();
	if (tooLarge || animation->gif->frameCount() < 2) {
		if (headOnly) {
			// nothing to say: this is what was asked for
		} else if (tooLarge) {
			Logger::log("[Image] GIF shown still: %zu bytes > %zu", bodySize, Utils::Image::maxAnimatedBytes());
		}
		return nullptr;
	}
	animation->dueAt = osGetTime() + delayMs;
	return animation;
}

std::shared_ptr<ImageManager::Animation> ImageManager::decodeApng(std::string body, int maxDim,
                                                                  Utils::Image::TiledData &tiled) {
	auto animation = std::make_shared<Animation>(std::make_unique<Utils::Apng::Decoder>(std::move(body), maxDim));
	if (!animation->apng->valid()) {
		return nullptr;
	}

	const int delayMs = animation->apng->next();
	tiled = animation->apng->copyPixels();
	if (animation->apng->memoryBytes() > Utils::Image::maxAnimatedBytes() || animation->apng->frameCount() < 2) {
		return nullptr;
	}
	animation->dueAt = osGetTime() + delayMs;
	return animation;
}

// A looping clip as an animation (on the roomy-stack thread: FFmpeg opens and decodes here).
void ImageManager::loadVideo(DecodeRequest &req) {
	auto clip = std::make_unique<Utils::MemVideo::Decoder>(std::move(req.body), Utils::Image::maxAnimatedDim());
	PendingTexture pending;
	pending.url = req.url;
	if (clip->valid()) {
		const int delayMs = clip->next();
		if (clip->producedFrames()) {
			pending.tiled = clip->copyPixels();
			pending.success = pending.tiled.pixels != nullptr;
			pending.width = pending.tiled.w;
			pending.height = pending.tiled.h;
			if (pending.success) {
				pending.animation = std::make_shared<Animation>(std::move(clip));
				pending.animation->dueAt = osGetTime() + delayMs;
			}
		}
	}
	if (!pending.success) {
		Logger::log("[Image] clip not decodable");
	}
	std::lock_guard<std::mutex> lock(cacheMutex);
	if (currentSessionId != req.sessionId) {
		if (pending.tiled.pixels) {
			free(pending.tiled.pixels);
		}
		return;
	}
	pendingTextures.push_back(pending);
}

void ImageManager::loadLottie(DecodeRequest &req) {
	if (currentSessionId != req.sessionId) {
		return;
	}
	if (req.video) {
		loadVideo(req);
		return;
	}

	auto player = std::make_unique<Utils::Lottie::Player>(std::move(req.body), req.animatedDim);
	PendingTexture pending;
	pending.url = req.url;
	if (player->valid()) {
		pending.tiled = player->copyPixels();
		pending.success = pending.tiled.pixels != nullptr;
		pending.width = pending.tiled.w;
		pending.height = pending.tiled.h;
		if (pending.success) {
			pending.animation = std::make_shared<Animation>(std::move(player));
		}
	}

	std::lock_guard<std::mutex> lock(cacheMutex);
	if (currentSessionId != req.sessionId) {
		if (pending.tiled.pixels) {
			free(pending.tiled.pixels);
		}
		return;
	}
	pendingTextures.push_back(pending);
}

void ImageManager::retire(std::unique_ptr<Utils::Lottie::Player> player) {
	{
		std::lock_guard<std::mutex> lock(animationMutex);
		if (stopAnimation) {
			return;
		}
		retiredPlayers.push_back(std::move(player));
	}
	lottieCv.notify_one();
}

void ImageManager::retire(std::unique_ptr<Utils::MemVideo::Decoder> clip) {
	{
		std::lock_guard<std::mutex> lock(animationMutex);
		if (stopAnimation) {
			return;
		}
		retiredClips.push_back(std::move(clip));
	}
	lottieCv.notify_one();
}

void ImageManager::runOnDecoder(std::function<void()> job) {
	{
		std::lock_guard<std::mutex> lock(decodeMutex);
		jobQueue.push_back(std::move(job));
	}
	decodeCv.notify_one();
}

void ImageManager::decode(DecodeRequest &req) {
	if (Utils::Lottie::hasLottiePath(req.url)) {
		{
			std::lock_guard<std::mutex> lock(animationMutex);
			lottieLoads.push_back(std::move(req));
		}
		lottieCv.notify_one();
		return;
	}

	if (Utils::Gif::isAnimUrl(req.url) && Utils::MemVideo::isVideo(req.body)) {
		req.video = true;
		{
			std::lock_guard<std::mutex> lock(animationMutex);
			lottieLoads.push_back(std::move(req));
		}
		lottieCv.notify_one();
		return;
	}

	Utils::Image::TiledData tiled;
	std::shared_ptr<Animation> animation;
	if (Utils::Gif::isGif(req.body)) {
		const size_t gifBytes = req.body.size();
		animation = decodeGif(std::move(req.body), tiled, req.still);
		if (!req.still && !isEmoji(req.url)) {
			Logger::log("[Image] GIF %s (%zu bytes)", animation ? "animated" : "shown still", gifBytes);
		}
	} else if (Utils::Apng::isApng(req.body)) {
		animation = decodeApng(std::move(req.body), req.animatedDim, tiled);
	} else {
		tiled = Utils::Image::decodeToTiled((const unsigned char *)req.body.data(), req.body.size());
	}

	if (!tiled.pixels && retryAsStill(req.url, req.priority)) {
		return;
	}

	PendingTexture pending;
	pending.url = req.url;
	pending.tiled = tiled;
	pending.animation = std::move(animation);
	pending.success = (tiled.pixels != nullptr);
	pending.width = tiled.w;
	pending.height = tiled.h;

	std::lock_guard<std::mutex> lock(cacheMutex);
	if (currentSessionId != req.sessionId) {
		if (tiled.pixels) {
			free(tiled.pixels);
		}
		return;
	}
	pendingTextures.push_back(pending);
}

void ImageManager::decoderWorker() {
	while (true) {
		DecodeRequest req;
		std::function<void()> job;
		{
			std::unique_lock<std::mutex> lock(decodeMutex);
			decodeCv.wait(lock, [this] { return stopDecoder || !jobQueue.empty() || !decodeQueue.empty(); });
			if (stopDecoder) {
				return;
			}
			if (!jobQueue.empty()) {
				job = std::move(jobQueue.front());
				jobQueue.pop_front();
			} else {
				req = std::move(decodeQueue.front());
				decodeQueue.pop_front();
			}
		}

		if (job) {
			job();
			continue;
		}

		if (currentSessionId != req.sessionId) {
			continue;
		}

		{
			std::unique_lock<std::mutex> lock(cacheMutex);
			pendingCv.wait(lock, [this] { return stopDecoder || pendingTextures.size() < MAX_PENDING_TEXTURES; });
		}
		if (stopDecoder || currentSessionId != req.sessionId) {
			continue;
		}

		decode(req);
	}
}

void ImageManager::animationWorker(bool lottie) {
	std::condition_variable &cv = lottie ? lottieCv : animationCv;
	const auto waitingForFrame = [lottie](const std::shared_ptr<Animation> &animation) {
		return animation->heavy() == lottie && animation->drawn && !animation->frameReady;
	};

	while (true) {
		std::vector<std::shared_ptr<Animation>> playing;
		std::vector<std::unique_ptr<Utils::Lottie::Player>> retired;
		std::vector<std::unique_ptr<Utils::MemVideo::Decoder>> retiredClipsHere;
		DecodeRequest load;
		bool loading = false;
		{
			std::unique_lock<std::mutex> lock(animationMutex);
			cv.wait(lock, [&] {
				return stopAnimation || (lottie && (!retiredPlayers.empty() || !retiredClips.empty() || !lottieLoads.empty())) ||
				       std::any_of(animations.begin(), animations.end(), waitingForFrame);
			});
			if (lottie) {
				retired.swap(retiredPlayers);
				retiredClipsHere.swap(retiredClips);
			}
			if (stopAnimation) {
				break;
			}
			playing = animations;
			if (lottie && !lottieLoads.empty()) {
				load = std::move(lottieLoads.front());
				lottieLoads.pop_front();
				loading = true;
			}
		}

		retired.clear();
		retiredClipsHere.clear();
		if (loading) {
			loadLottie(load);
		}

		const u64 now = osGetTime();
		for (const auto &animation : playing) {
			if (!waitingForFrame(animation) || now < animation->dueAt) {
				continue;
			}
			animation->dueAt = std::max(animation->dueAt + animation->next(), now);
			animation->frameReady = true;
		}
		svcSleepThread(ANIMATION_POLL_NS);
	}
}

void ImageManager::uploadAnimationFrames() {
	std::lock_guard<std::mutex> lock(animationMutex);
	for (const auto &animation : animations) {
		if (!animation->frameReady) {
			continue;
		}
		memcpy(animation->tex->data, animation->pixels(), animation->pixelBytes());
		GSPGPU_FlushDataCache(animation->tex->data, animation->pixelBytes());

		animation->drawn = false;
		animation->frameReady = false;
		Utils::requestRedraw();
	}
}

void ImageManager::markDrawn(const std::shared_ptr<Animation> &animation) {
	if (!animation || animation->drawn) {
		return;
	}
	{
		std::lock_guard<std::mutex> lock(animationMutex);
		animation->drawn = true;
	}
	(animation->heavy() ? lottieCv : animationCv).notify_one();
}

void ImageManager::update() {
	uploadAnimationFrames();

	PendingTexture p;
	{
		std::lock_guard<std::mutex> lock(cacheMutex);
		if (pendingTextures.empty()) {
			return;
		}
		p = std::move(pendingTextures.front());
		pendingTextures.pop_front();
	}
	pendingCv.notify_one();

	bool decoded = p.success && p.tiled.pixels;
	const size_t imageBytes = p.tiled.vramSize + (p.animation ? p.animation->memoryBytes() : 0);

	if (decoded) {
		std::lock_guard<std::mutex> lock(cacheMutex);
		while (currentCacheBytes + imageBytes > getCacheBudget() && !lruList.empty()) {
			evictOldest();
		}
	}

	ImageInfo info;
	if (decoded) {
		C3D_Tex *tex = nullptr;
		while (!(tex = Utils::Image::createTexture(p.tiled))) {
			std::lock_guard<std::mutex> lock(cacheMutex);
			if (lruList.empty()) {
				break;
			}
			Logger::log("[Image] C3D_TexInit failed. Evicting texture to free VRAM...");
			evictOldest();
		}

		if (tex) {
			info.tex = tex;
			info.originalW = p.width;
			info.originalH = p.height;
			info.vramSize = imageBytes;
			if (p.animation) {
				p.animation->tex = tex;
				info.animation = p.animation;
				std::lock_guard<std::mutex> lock(animationMutex);
				animations.push_back(p.animation);
			}
		} else {
			info.failed = true;
			Logger::log("[Image] C3D_TexInit completely failed for %s", p.url.c_str());
		}
	} else {
		info.failed = true;
	}

	if (p.tiled.pixels) {
		free(p.tiled.pixels);
		p.tiled.pixels = nullptr;
	}

	std::lock_guard<std::mutex> lock(cacheMutex);
	fetchingUrls.erase(p.url);
	textureCache[p.url] = info;
	if (info.tex) {
		currentCacheBytes += info.vramSize;
		touchImage(p.url);
	}
	generation++;
	Utils::requestRedraw();
}

} // namespace UI
