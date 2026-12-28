#ifndef IMAGE_MANAGER_H
#define IMAGE_MANAGER_H

#include "network/network_manager.h"
#include "utils/image_utils.h"
#include "utils/worker_thread.h"
#include <atomic>
#include <citro2d.h>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Utils {
namespace Lottie {
class Player;
} // namespace Lottie
namespace MemVideo {
class Decoder;
} // namespace MemVideo
} // namespace Utils

namespace UI {

class ImageManager {
  public:
	static ImageManager &getInstance();

	void init();
	void shutdown();

	struct Animation;

	struct ImageInfo {
		C3D_Tex *tex = nullptr;
		int originalW = 0;
		int originalH = 0;
		size_t vramSize = 0;
		bool failed = false;
		std::shared_ptr<Animation> animation;
	};

	C3D_Tex *getImage(const std::string &url);
	ImageInfo getImageInfo(std::string_view url);

	C3D_Tex *getLocalImage(std::string_view path, bool noResize = false);

	// Whole size of a GIF whose start was fetched for its still (Utils::Gif::stillUrl); 0 when not known.
	size_t knownSize(const std::string &url);

	void prefetch(const std::string &url, int origW = 0, int origH = 0,
	              Network::RequestPriority priority = Network::RequestPriority::BACKGROUND);

	void update();

	// A frame only advances once the previous one reached the screen, which is
	// what stops a GIF that has scrolled away.
	void markDrawn(const std::shared_ptr<Animation> &animation);

	void runOnDecoder(std::function<void()> job);

	void clear();
	void clearFailed(const std::string &url);
	void clearRemote();
	uint32_t getGeneration() const { return generation; }

	size_t getCacheBytes();
	size_t getCacheCount();
	static size_t getCacheBudget();

  private:
	ImageManager() = default;
	~ImageManager();

	struct PendingTexture {
		std::string url;
		C3D_Tex *tex = nullptr;
		Utils::Image::TiledData tiled;
		std::shared_ptr<Animation> animation;
		int width = 0;
		int height = 0;
		bool success = false;
	};

	struct DecodeRequest {
		std::string url;
		std::string body;
		int sessionId = 0;
		Network::RequestPriority priority;
		int animatedDim = 0;
		bool still = false; // only the start of a GIF: its first frame is shown, nothing plays
		bool video = false; // a looping clip (MP4 / WebM) to play like a GIF
	};

	std::map<std::string, ImageInfo, std::less<>> textureCache;
	std::list<std::string> lruList;
	std::set<std::string> fetchingUrls;
	std::set<std::string> stillFallback;
	std::map<std::string, size_t> gifSizes; // GIF address -> size of the file, learnt from a ranged fetch
	std::deque<PendingTexture> pendingTextures;
	std::deque<DecodeRequest> decodeQueue;
	// clear() must not drop these.
	std::deque<std::function<void()>> jobQueue;

	std::mutex cacheMutex;
	std::mutex decodeMutex;
	std::condition_variable decodeCv;
	std::condition_variable pendingCv;
	Utils::WorkerThread decoderThread;
	std::atomic<bool> stopDecoder{false};

	std::vector<std::shared_ptr<Animation>> animations;
	std::mutex animationMutex;
	std::condition_variable animationCv;
	Utils::WorkerThread animationThread;
	bool stopAnimation = false;

	std::deque<DecodeRequest> lottieLoads;
	std::vector<std::unique_ptr<Utils::Lottie::Player>> retiredPlayers;
	std::vector<std::unique_ptr<Utils::MemVideo::Decoder>> retiredClips; // freed on the thread that has the stack for it
	std::condition_variable lottieCv;
	Utils::WorkerThread lottieThread;

	std::atomic<int> currentSessionId{0};
	std::atomic<uint32_t> generation{0};

	static constexpr size_t MIN_CACHE_ENTRIES = 8;
	static constexpr size_t MAX_PENDING_TEXTURES = 4;
	size_t currentCacheBytes = 0;
	void touchImage(const std::string &url);
	void evictOldest();
	void releaseTexture(const ImageInfo &info);
	void freePendingLocked();
	bool retryAsStill(const std::string &url, Network::RequestPriority priority);
	void prefetchGifHead(const std::string &key, int origW, int origH, Network::RequestPriority priority);
	void prefetchClip(const std::string &key, Network::RequestPriority priority);
	void loadVideo(DecodeRequest &req);
	std::shared_ptr<Animation> decodeGif(std::string body, Utils::Image::TiledData &tiled, bool headOnly = false);
	std::shared_ptr<Animation> decodeApng(std::string body, int maxDim, Utils::Image::TiledData &tiled);
	void loadLottie(DecodeRequest &req);
	void retire(std::unique_ptr<Utils::Lottie::Player> player);
	void retire(std::unique_ptr<Utils::MemVideo::Decoder> clip);
	void uploadAnimationFrames();
	void decode(DecodeRequest &req);
	void decoderWorker();
	void animationWorker(bool lottie);
};

} // namespace UI

#endif // IMAGE_MANAGER_H
