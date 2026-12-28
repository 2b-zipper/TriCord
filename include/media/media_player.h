#ifndef MEDIA_PLAYER_H
#define MEDIA_PLAYER_H

#include <3ds.h>
#include <citro2d.h>
#include <string>

// Video / audio attachment player (adapted from Red3D's video player).
//   url -> downloaded to the SD card cache -> FFmpeg (MP4/MOV, WebM, OGG, MP3, WAV)
//   video thread : H.264 / VP8 -> YUV -> RGB565 tiled texture, queue of 3 frames
//   audio thread : AAC / Opus / Vorbis / MP3 / PCM -> 16-bit stereo -> NDSP channel 2
//   main thread  : shows the frame whose timestamp matches the audio clock
// Only one media plays at a time; every function is meant for the main thread.
namespace Media {

enum class PlayerStatus { IDLE, DOWNLOADING, LOADING, PLAYING, PAUSED, ENDED, ERROR };

class Player {
  public:
	static bool available(); // compiled with FFmpeg

	// sizeHint: expected size in bytes (0 if unknown), only used for the progress bar.
	static bool open(const std::string &url, const std::string &fileName, uint64_t sizeHint);
	static void close();
	// Once per frame before drawing: uploads the latest decoded image to the GPU.
	static void frame();
	static const C2D_Image *image(); // nullptr until a frame is ready (or audio only)

	static PlayerStatus status();
	static std::string error();
	static int downloadPercent(); // -1 while unknown
	static float position();
	static float duration();
	static bool hasVideo();
	static bool hasAudio();
	static bool soundAvailable(); // NDSP is up (needs sdmc:/3ds/dspfirm.cdc)
	static void setSoundAvailable(bool ok); // called once by main after ndspInit
	static int videoWidth();
	static int videoHeight();
	// Why the picture only changes now and then ("1280x720 > 360p"), or "".
	static std::string notice();
	static bool buffering();

	static void togglePause();
	static void seek(float seconds);
	static void seekBy(float delta);
	static bool canSeek();
	static void setVolume(float v); // 0..1
	static float volume();

	// Copy of the downloaded file (for "save to SD").
	static std::string cachedFile();

	static void shutdown();
};

} // namespace Media

#endif // MEDIA_PLAYER_H
