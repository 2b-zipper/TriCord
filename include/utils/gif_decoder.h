#pragma once
#include "utils/image_utils.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Utils {
namespace Gif {

bool isGif(const std::string &data);
bool hasGifPath(const std::string &url);
// .png / .jpg / .jpeg before any query: a still image stb_image reads.
bool hasStillImagePath(const std::string &url);

// Tenor keeps every rendition of a GIF under one id; the last five characters of the id pick the rendition.
// Returns the 220px GIF (AAAAM) of any media.tenor.com address (png preview, mp4, full GIF), or "" when the
// address is not a Tenor media one. The chat and the GIF picker use this same address, so what the picker
// loaded is already in the cache when the message shows.
std::string tenorGifUrl(const std::string &url);

// The first frame of a GIF alone. Discord's GIF picker now serves Klipy, whose GIFs run from 200 KB to 16 MB:
// too big to fetch for a thumbnail. ImageManager treats an address ending in "#still" as "fetch only the start
// of the file (a Range request) and show its first frame", cached under that address. It also learns the
// file's real size from the answer (knownSize), which tells whether the whole GIF is worth playing.
std::string stillUrl(const std::string &gifUrl);
bool isStillUrl(const std::string &url);
std::string stripStill(const std::string &url); // the file's own address (unchanged when it has no marker)
// A looping video clip shown as a GIF (a gifv embed's MP4/WebM, see MemVideo): its address + "#anim". ImageManager
// fetches the file as it is (no resizing proxy parameters) and decodes it with FFmpeg when it is a video.
std::string animUrl(const std::string &clipUrl);
bool isAnimUrl(const std::string &url);
std::string stripAnim(const std::string &url);
// How much of a GIF's start to fetch for its first frame, from its size in pixels (0 = unknown).
size_t headBytes(int width, int height);
// Whether a GIF of this size (0 = not known yet) is worth downloading to play in the picker / a preview.
bool worthPlaying(size_t bytes);

// Frames are decoded one at a time onto a single canvas, so a long GIF costs
// its file size rather than its frame count. The canvas stays in texture layout
// as RGBA5551, so a finished frame uploads with a memcpy.
class Decoder {
  public:
	Decoder(std::string source, int maxDim);
	Decoder(const Decoder &) = delete;
	Decoder &operator=(const Decoder &) = delete;

	bool valid() const { return !canvas.empty(); }
	int frameCount() const { return frames; }
	// Counts the backup canvas up front, since it is only allocated once a frame asks for it.
	size_t memoryBytes() const { return data.size() + pixelBytes() * 2; }

	// Composites the next frame, wrapping at the end, and returns how long it
	// stays up in milliseconds.
	int next();

	const void *pixels() const { return canvas.data(); }
	size_t pixelBytes() const { return canvas.size() * sizeof(uint16_t); }
	Image::TiledData copyPixels() const;

  private:
	static constexpr int DEFAULT_DELAY_MS = 100;

	struct Rect {
		int left = 0;
		int top = 0;
		int width = 0;
		int height = 0;
	};

	struct GraphicControl {
		int disposal = 0;
		int delayMs = DEFAULT_DELAY_MS;
		int transparent = -1;
	};

	bool scan();
	void buildSampling(int maxDim);
	void rewind();
	void dispose();
	void readExtension(GraphicControl &control);
	void decodeImage(const GraphicControl &control);
	void decodeRaster(const Rect &rect, const uint16_t *palette, int transparent, bool interlaced);
	void skipSubBlocks(size_t &position) const;
	uint16_t *rowAt(int y);

	std::string data;
	const uint8_t *in = nullptr;
	size_t size = 0;
	size_t firstBlock = 0;
	size_t cursor = 0;

	int screenW = 0;
	int screenH = 0;
	int targetW = 0;
	int targetH = 0;
	int p2w = 0;
	int p2h = 0;
	int frames = 0;

	int disposal = 0;
	Rect disposalRect;

	uint16_t globalPalette[256] = {};
	uint16_t localPalette[256] = {};

	std::vector<uint16_t> canvas;
	std::vector<uint16_t> backup;
	std::vector<int> columns;
	std::vector<int> rows;
};

} // namespace Gif
} // namespace Utils
