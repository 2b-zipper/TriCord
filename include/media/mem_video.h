#ifndef MEM_VIDEO_H
#define MEM_VIDEO_H

#include "utils/image_utils.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#ifdef HAVE_FFMPEG
struct AVFormatContext;
struct AVIOContext;
struct AVCodecContext;
struct AVPacket;
struct AVFrame;
#endif

namespace Utils {
namespace MemVideo {

// A "GIF" that is a short looping video (an MP4 or WebM clip, what Discord's gifv embeds point at since the GIF
// search moved from Tenor to Klipy), decoded from memory with FFmpeg and played like a GIF: the same canvas in
// texture layout (RGBA5551), the same next() / pixels() interface as Utils::Gif::Decoder.
// Without FFmpeg (HAVE_FFMPEG) nothing is valid and the caller keeps its still picture.

constexpr bool available() {
#ifdef HAVE_FFMPEG
	return true;
#else
	return false;
#endif
}

// FFmpeg is built without threads, so opening and closing codecs must not overlap between threads (the media
// player, the video receiver and the clip decoder): everyone takes this lock around them.
void lockFFmpeg();
void unlockFFmpeg();

// MP4 / MOV ("ftyp" at byte 4) or WebM / Matroska (EBML magic).
bool isVideo(const std::string &data);

class Decoder {
  public:
	Decoder(std::string source, int maxDim);
	~Decoder();
	Decoder(const Decoder &) = delete;
	Decoder &operator=(const Decoder &) = delete;

	bool valid() const { return ready; }
	// Something was decoded (checked after the first next()).
	bool producedFrames() const { return produced; }
	// A clip loops: it always animates.
	int frameCount() const { return 2; }
	size_t memoryBytes() const { return data.size() + pixelBytes() + 700 * 1024; }

	// Decodes the next picture onto the canvas (the clip starts again at its end) and returns how long it stays
	// up, in milliseconds.
	int next();

	const void *pixels() const { return canvas.data(); }
	size_t pixelBytes() const { return canvas.size() * sizeof(uint16_t); }
	Image::TiledData copyPixels() const;

  private:
	void close();
	void buildMaps(int srcW, int srcH, bool keepCanvas);
	bool convert(const void *frame);
	int takeFrame();

	std::string data;
	bool ready = false;
	bool produced = false;
	int targetW = 0, targetH = 0, p2w = 0, p2h = 0;
	int mapW = 0, mapH = 0;
	int maxDim = 0;
	int streamIndex = -1;
	double timeBase = 0.0;
	double lastPts = -1.0;
	int defaultDelayMs = 66;
	std::vector<uint16_t> canvas;
	std::vector<int> xmap, ymap;
	size_t readPos = 0;

#ifdef HAVE_FFMPEG
	static int readCallback(void *opaque, uint8_t *buffer, int size);
	static int64_t seekCallback(void *opaque, int64_t offset, int whence);
	AVFormatContext *fmt = nullptr;
	AVIOContext *avio = nullptr;
	AVCodecContext *dec = nullptr;
	AVPacket *pkt = nullptr;
	AVFrame *frm = nullptr;
#endif
};

} // namespace MemVideo
} // namespace Utils

#endif // MEM_VIDEO_H
