#ifndef MEDIA_OVERLAY_H
#define MEDIA_OVERLAY_H

#include "discord/types.h"
#include "utils/image_utils.h"
#include "utils/worker_thread.h"
#include <3ds.h>
#include <atomic>
#include <citro2d.h>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace UI {

// Full-screen layer of the message screen for everything media:
//   - choosing what to send (camera, photo album, any file on the SD card), with a caption and spoiler option
//   - taking a photo with the console's cameras
//   - playing video / audio attachments (Media::Player)
//   - viewing an image attachment with zoom
//   - pinned messages of the channel
// While open it owns both screens and all input.
class MediaOverlay {
  public:
	struct SendRequest {
		std::vector<std::string> paths;
		std::string caption;
		bool spoiler = false;
	};

	MediaOverlay();
	~MediaOverlay();

	bool isOpen() const { return mode != Mode::NONE; }
	bool isAnimating() const;

	void openSourceMenu(const std::string &caption = "");
	void openPlayer(const Discord::Attachment &attachment);
	void openImage(const Discord::Attachment &attachment, const std::string &url);
	void openPins(const std::string &channelId);
	void close();

	// Keyboard dialogs block; the caller must not hold locks the network threads need.
	void update(u32 kDown, u32 kHeld);
	void renderTop();
	void renderBottom();

	std::function<void(const SendRequest &)> onSend;
	std::function<void(const std::string &messageId)> onJumpTo;

	// Saves an attachment to sdmc:/3ds/TriCord/downloads in the background.
	static void downloadAttachment(const Discord::Attachment &attachment);
	// Toasts from background transfers, shown from the main thread.
	static void flushToasts();

	static bool isVideo(const Discord::Attachment &a);
	static bool isAudio(const Discord::Attachment &a);
	static bool isImage(const Discord::Attachment &a);

  private:
	enum class Mode { NONE, SOURCE_MENU, FILES, CAMERA, CONFIRM, PLAYER, IMAGE, PINS };

	struct FileEntry {
		std::string name;
		bool dir = false;
		uint64_t size = 0;
	};

	Mode mode = Mode::NONE;
	Mode confirmReturn = Mode::SOURCE_MENU;
	int menuIndex = 0;
	int repeatFrames = 0;

	// file browser
	std::string currentDir;
	std::vector<FileEntry> entries;
	int fileIndex = 0;
	float fileScroll = 0.0f;
	std::set<std::string> picked;
	bool touchDragging = false;
	int touchStartY = 0;
	float touchStartScroll = 0.0f;
	bool touchMoved = false;

	// confirmation
	SendRequest pending;
	int confirmIndex = 0;

	// image previews (file browser, confirmation, camera result) decoded off the main thread
	std::string previewWanted;
	std::string previewShown;
	u64 previewWantedAt = 0;
	C3D_Tex *previewTex = nullptr;
	int previewW = 0, previewH = 0;
	Utils::WorkerThread previewThread;
	std::mutex previewMutex;
	std::string previewDecoding;
	Utils::Image::TiledData previewTiled;
	std::atomic<bool> previewReady{false};
	bool previewFailed = false;
	std::atomic<bool> previewBusy{false};

	// camera
	// A capture thread re-arms every frame at once and restarts the port after a buffer overrun
	// (polling from the UI loop missed frames and the camera stopped for good).
	bool camActive = false;
	bool camInner = false;
	u16 *camBuf = nullptr;    // DMA target of the camera port
	u16 *camLast = nullptr;   // last complete frame (linear RGB565), for the photo
	u16 *camTiled = nullptr;  // last frame converted to the texture layout
	u32 camTransfer = 0;
	std::mutex camMutex;
	std::atomic<bool> camRun{false};
	std::atomic<bool> camNewFrame{false};
	std::atomic<int> camRestarts{0};
	Utils::WorkerThread camCaptureThread;
	C3D_Tex camTex;
	bool camTexOk = false;
	bool camFrame = false;
	void captureLoop();
	std::atomic<int> camSaving{0}; // 0 idle, 1 encoding, 2 done, 3 failed
	std::string camSavedPath;
	Utils::WorkerThread camThread;
	u8 *camRgb = nullptr;

	// player / image viewer
	Discord::Attachment current;
	std::string imageUrl;
	float zoom = 1.0f;
	float panX = 0.0f, panY = 0.0f;
	touchPosition lastTouch{};
	bool seekDragging = false;

	// pins
	std::string pinsChannel;
	std::vector<Discord::Message> pins;
	std::shared_ptr<std::atomic<int>> pinsState; // 0 loading, 1 loaded
	std::shared_ptr<std::vector<Discord::Message>> pinsResult;
	std::shared_ptr<std::mutex> pinsMutex;
	int pinIndex = 0;

	void updateSourceMenu(u32 kDown, u32 kHeld);
	void updateFiles(u32 kDown, u32 kHeld);
	void updateCamera(u32 kDown, u32 kHeld);
	void updateConfirm(u32 kDown, u32 kHeld);
	void updatePlayer(u32 kDown, u32 kHeld);
	void updateImage(u32 kDown, u32 kHeld);
	void updatePins(u32 kDown, u32 kHeld);

	void renderSourceTop();
	void renderSourceBottom();
	void renderFilesTop();
	void renderFilesBottom();
	void renderCameraTop();
	void renderCameraBottom();
	void renderConfirmTop();
	void renderConfirmBottom();
	void renderPlayerTop();
	void renderPlayerBottom();
	void renderImageTop();
	void renderImageBottom();
	void renderPinsTop();
	void renderPinsBottom();

	void openDir(const std::string &dir);
	void chooseFile(const std::string &path);
	void goToConfirm(Mode from);
	void editCaption();

	bool stepSelection(u32 kDown, u32 kHeld, int &index, int count, int page);

	void requestPreview(const std::string &path);
	void pumpPreview();
	void freePreview();
	void drawPreview(float x, float y, float maxW, float maxH);

	bool startCamera();
	void stopCamera();
	void pumpCamera();
	void takePhoto();
};

} // namespace UI

#endif // MEDIA_OVERLAY_H
