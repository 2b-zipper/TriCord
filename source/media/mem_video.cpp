#include "media/mem_video.h"
#include "log.h"

#include <3ds.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}
#endif

namespace Utils {
namespace MemVideo {

namespace {

constexpr int MIN_TEXTURE_SIDE = 8;
constexpr int MIN_DELAY_MS = 20;
constexpr int MAX_DELAY_MS = 300;

inline uint32_t tileIndex(int x, int y, int tw) {
	return ((((y >> 3) * (tw >> 3) + (x >> 3)) << 6) +
	        ((x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3)));
}

inline int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

} // namespace

namespace {
LightLock &ffLockObject() {
	static LightLock lock = [] {
		LightLock l;
		LightLock_Init(&l);
		return l;
	}();
	return lock;
}
} // namespace

void lockFFmpeg() { LightLock_Lock(&ffLockObject()); }
void unlockFFmpeg() { LightLock_Unlock(&ffLockObject()); }

bool isVideo(const std::string &d) {
	if (d.size() < 12) {
		return false;
	}
	const unsigned char *p = reinterpret_cast<const unsigned char *>(d.data());
	if (memcmp(p + 4, "ftyp", 4) == 0) {
		return true;
	}
	return p[0] == 0x1A && p[1] == 0x45 && p[2] == 0xDF && p[3] == 0xA3;
}

#ifdef HAVE_FFMPEG

int Decoder::readCallback(void *opaque, uint8_t *buffer, int size) {
	auto *self = static_cast<Decoder *>(opaque);
	if (self->readPos >= self->data.size()) {
		return AVERROR_EOF;
	}
	const size_t n = std::min<size_t>((size_t)size, self->data.size() - self->readPos);
	memcpy(buffer, self->data.data() + self->readPos, n);
	self->readPos += n;
	return (int)n;
}

int64_t Decoder::seekCallback(void *opaque, int64_t offset, int whence) {
	auto *self = static_cast<Decoder *>(opaque);
	whence &= ~AVSEEK_FORCE;
	const int64_t size = (int64_t)self->data.size();
	if (whence == AVSEEK_SIZE) {
		return size;
	}
	int64_t to = offset;
	if (whence == SEEK_CUR) {
		to += (int64_t)self->readPos;
	} else if (whence == SEEK_END) {
		to += size;
	}
	if (to < 0 || to > size) {
		return -1;
	}
	self->readPos = (size_t)to;
	return to;
}

Decoder::Decoder(std::string source, int maxDimension) : data(std::move(source)), maxDim(maxDimension) {
	if (!isVideo(data)) {
		return;
	}
	unsigned char *iobuf = (unsigned char *)av_malloc(16 * 1024);
	if (!iobuf) {
		return;
	}
	avio = avio_alloc_context(iobuf, 16 * 1024, 0, this, readCallback, nullptr, seekCallback);
	if (!avio) {
		av_free(iobuf);
		return;
	}
	fmt = avformat_alloc_context();
	if (!fmt) {
		close();
		return;
	}
	fmt->pb = avio;
	fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
	lockFFmpeg();
	const bool opened = avformat_open_input(&fmt, nullptr, nullptr, nullptr) >= 0;
	unlockFFmpeg();
	if (!opened) {
		fmt = nullptr; // freed by FFmpeg on failure
		close();
		return;
	}
	streamIndex = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	if (streamIndex >= 0 && fmt->streams[streamIndex]->codecpar->width <= 0) {
		fmt->probesize = 256 * 1024;
		lockFFmpeg(); // it opens a codec inside
		avformat_find_stream_info(fmt, nullptr);
		unlockFFmpeg();
		streamIndex = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	}
	if (streamIndex < 0) {
		close();
		return;
	}
	AVStream *st = fmt->streams[streamIndex];
	const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
	if (!codec) {
		Logger::log("[Clip] no decoder for codec %d", (int)st->codecpar->codec_id);
		close();
		return;
	}
	dec = avcodec_alloc_context3(codec);
	if (!dec || avcodec_parameters_to_context(dec, st->codecpar) < 0) {
		close();
		return;
	}
	dec->thread_count = 1;
	dec->skip_loop_filter = AVDISCARD_ALL; // a small picture: the deblocking filter is not worth its time
	dec->flags2 |= AV_CODEC_FLAG2_FAST;
	lockFFmpeg();
	const bool codecOpen = avcodec_open2(dec, codec, nullptr) >= 0;
	unlockFFmpeg();
	if (!codecOpen) {
		close();
		return;
	}
	pkt = av_packet_alloc();
	frm = av_frame_alloc();
	const int srcW = st->codecpar->width, srcH = st->codecpar->height;
	if (!pkt || !frm || srcW <= 0 || srcH <= 0 || srcW > 4096 || srcH > 4096) {
		close();
		return;
	}
	timeBase = av_q2d(st->time_base);
	const double fps = av_q2d(st->avg_frame_rate);
	if (fps > 1.0 && fps < 60.0) {
		defaultDelayMs = std::max(MIN_DELAY_MS, (int)(1000.0 / fps));
	}
	buildMaps(srcW, srcH, false);
	ready = true;
}

// The canvas (and the texture made from its first picture) never changes size: if the video's frames turn out
// to be another size than its header said, only the sampling maps follow.
void Decoder::buildMaps(int srcW, int srcH, bool keepCanvas) {
	mapW = srcW;
	mapH = srcH;
	if (keepCanvas) {
		xmap.resize(targetW);
		ymap.resize(targetH);
		for (int x = 0; x < targetW; x++) {
			xmap[x] = x * srcW / targetW;
		}
		for (int y = 0; y < targetH; y++) {
			ymap[y] = y * srcH / targetH;
		}
		return;
	}
	targetW = srcW;
	targetH = srcH;
	if (targetW > maxDim || targetH > maxDim) {
		if (srcW >= srcH) {
			targetW = maxDim;
			targetH = std::max(1, maxDim * srcH / srcW);
		} else {
			targetH = maxDim;
			targetW = std::max(1, maxDim * srcW / srcH);
		}
	}
	p2w = MIN_TEXTURE_SIDE;
	p2h = MIN_TEXTURE_SIDE;
	while (p2w < targetW) {
		p2w *= 2;
	}
	while (p2h < targetH) {
		p2h *= 2;
	}
	canvas.assign((size_t)p2w * p2h, 0);
	xmap.resize(targetW);
	ymap.resize(targetH);
	for (int x = 0; x < targetW; x++) {
		xmap[x] = x * srcW / targetW;
	}
	for (int y = 0; y < targetH; y++) {
		ymap[y] = y * srcH / targetH;
	}
}

void Decoder::close() {
	lockFFmpeg();
	av_frame_free(&frm);
	av_packet_free(&pkt);
	avcodec_free_context(&dec);
	if (fmt) {
		avformat_close_input(&fmt);
	}
	unlockFFmpeg();
	if (avio) {
		av_freep(&avio->buffer);
		avio_context_free(&avio);
	}
	ready = false;
}

Decoder::~Decoder() { close(); }

// Planar YUV 4:2:0 to RGBA5551 in texture order, nearest-neighbour scaled to the canvas.
bool Decoder::convert(const void *frame) {
	const AVFrame *f = static_cast<const AVFrame *>(frame);
	if ((f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) || !f->data[0] || !f->data[1] ||
	    !f->data[2] || f->width <= 0 || f->height <= 0) {
		return false;
	}
	if (f->width != mapW || f->height != mapH) {
		buildMaps(f->width, f->height, true);
	}
	for (int y = 0; y < targetH; y++) {
		const int sy = ymap[y];
		const uint8_t *Y = f->data[0] + (size_t)sy * f->linesize[0];
		const uint8_t *U = f->data[1] + (size_t)(sy >> 1) * f->linesize[1];
		const uint8_t *V = f->data[2] + (size_t)(sy >> 1) * f->linesize[2];
		for (int x = 0; x < targetW; x++) {
			const int sx = xmap[x];
			const int yy = (Y[sx] - 16) * 298;
			const int u = U[sx >> 1] - 128, v = V[sx >> 1] - 128;
			const int r = clamp255((yy + 409 * v + 128) >> 8);
			const int g = clamp255((yy - 100 * u - 208 * v + 128) >> 8);
			const int b = clamp255((yy + 516 * u + 128) >> 8);
			canvas[tileIndex(x, y, p2w)] = (uint16_t)(((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1);
		}
	}
	return true;
}

int Decoder::next() {
	if (!ready) {
		return defaultDelayMs;
	}
	int restarts = 0;
	bool draining = false;
	for (int guard = 0; guard < 2000; guard++) {
		// A picture may already be waiting in the decoder (a packet can give several, or none).
		if (avcodec_receive_frame(dec, frm) == 0) {
			if (const int delay = takeFrame()) {
				return delay;
			}
			continue;
		}
		const int rc = av_read_frame(fmt, pkt);
		if (rc < 0) {
			// The end of the clip: the last pictures still held by the decoder first, then from the start again.
			// Twice in a row without a picture: nothing decodes.
			if (!draining) {
				draining = true;
				avcodec_send_packet(dec, nullptr);
				continue;
			}
			if (restarts++ >= 2 || av_seek_frame(fmt, streamIndex, 0, AVSEEK_FLAG_BACKWARD) < 0) {
				break;
			}
			avcodec_flush_buffers(dec);
			draining = false;
			lastPts = -1.0;
			continue;
		}
		if (pkt->stream_index != streamIndex) {
			av_packet_unref(pkt);
			continue;
		}
		const int sent = avcodec_send_packet(dec, pkt);
		av_packet_unref(pkt);
		if (sent < 0 && sent != AVERROR(EAGAIN)) {
			continue;
		}
		if (avcodec_receive_frame(dec, frm) != 0) {
			continue;
		}
		if (const int delay = takeFrame()) {
			return delay;
		}
	}
	return defaultDelayMs;
}

// The frame in `frm`: onto the canvas. Returns how long it stays up (ms), 0 if it could not be used.
int Decoder::takeFrame() {
	int delay = defaultDelayMs;
	const int64_t ts = frm->best_effort_timestamp != AV_NOPTS_VALUE ? frm->best_effort_timestamp : frm->pts;
	if (ts != AV_NOPTS_VALUE) {
		const double pts = ts * timeBase;
		if (lastPts >= 0.0 && pts > lastPts) {
			delay = (int)((pts - lastPts) * 1000.0);
		}
		lastPts = pts;
	}
	const bool ok = convert(frm);
	av_frame_unref(frm);
	if (!ok) {
		return 0;
	}
	produced = true;
	return std::max(MIN_DELAY_MS, std::min(MAX_DELAY_MS, delay));
}

#else // no FFmpeg: a clip is never valid, the caller keeps the still picture

Decoder::Decoder(std::string source, int maxDimension) : data(std::move(source)), maxDim(maxDimension) {}
Decoder::~Decoder() {}
void Decoder::close() {}
void Decoder::buildMaps(int, int, bool) {}
bool Decoder::convert(const void *) { return false; }
int Decoder::next() { return defaultDelayMs; }

#endif

Image::TiledData Decoder::copyPixels() const {
	Image::TiledData tiled;
	tiled.pixels = (u32 *)malloc(pixelBytes());
	if (!tiled.pixels) {
		return tiled;
	}
	memcpy(tiled.pixels, pixels(), pixelBytes());
	tiled.w = targetW;
	tiled.h = targetH;
	tiled.p2w = p2w;
	tiled.p2h = p2h;
	tiled.vramSize = pixelBytes();
	tiled.format = GPU_RGBA5551;
	return tiled;
}

} // namespace MemVideo
} // namespace Utils
