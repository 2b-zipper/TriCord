// Video / audio attachment player. Adapted from Red3D's v.redd.it player (video.c): same decoding
// threads, frame queue and audio-clock synchronisation, but the source is a single file that is
// downloaded to the SD card first (Discord attachments are complete MP4/WebM/OGG/MP3 files, often
// with the index at the end, so they cannot be played while streaming).
#include "media/media_player.h"
#include "core/config.h"

#ifdef HAVE_FFMPEG

#include "log.h"
#include "media/mem_video.h"
#include "network/transfer.h"
#include "utils/redraw.h"
#include "utils/system_utils.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}

namespace Media {

namespace {

constexpr int VQ = 3;             // frames decoded ahead
constexpr int NBUF = 8;           // NDSP buffers
constexpr int BUF_FRAMES = 2048;  // stereo samples per buffer (~43 ms at 48 kHz)
constexpr int CH = 2;             // NDSP channel: 0 = voice chat, 1 = UI sounds
constexpr s64 MS = 1000000LL;     // nanoseconds per millisecond
constexpr const char *CACHE_DIR = "sdmc:/3ds/TriCord/cache/media";
constexpr uint64_t CACHE_LIMIT = 96ull * 1024 * 1024;

// ---- state ------------------------------------------------------------------------------------

volatile bool s_stop;
volatile PlayerStatus s_status = PlayerStatus::IDLE;
char s_error[192]; // written by the worker threads before they publish ERROR
char s_dlError[160]; // why the download stopped (cacheThread)
std::string s_url, s_name, s_path;
uint64_t s_sizeHint;
bool s_cpuLimitRaised; // Old 3DS: core 1 lent to the decoder (APT_SetAppCpuTimeLimit)
bool s_ndspOk;
bool s_new3ds;
double s_duration;
volatile bool s_hasVideo, s_videoChecked;
int s_srcW, s_srcH;
AVDiscard s_baseSkip = AVDISCARD_DEFAULT; // what the video decodes when not late (360p cap)
bool s_tooBig = false;     // the video is bigger than this console plays (trackOpen): videoThread says so
int s_tooBigLimit = 0;
volatile bool s_resyncWanted = false; // the picture is more than a second behind the sound: jump to where the sound is
u64 s_lastResync = 0;
char s_notice[48];                        // always empty now: a video is never reduced to its key frames

Thread s_vthread, s_athread;
LightLock s_ffLock; // FFmpeg is built without pthreads: the player's own open/close calls are serialised
bool s_ffLockReady;

// frame queue
u16 *s_vq[VQ];
double s_vq_pts[VQ];
int s_vq_r, s_vq_n;
LightLock s_vq_lock;
CondVar s_vq_cv;
int s_dw, s_dh, s_tw, s_th;
volatile bool s_dims_ready, s_vdone;
u64 s_open_ms;

// texture
C3D_Tex s_tex;
Tex3DS_SubTexture s_sub;
C2D_Image s_img;
bool s_tex_ok, s_has_frame, s_tex_free_pending;

// audio
volatile int s_audio_state; // 0 waiting, 1 active, 2 none
volatile bool s_adone;
volatile int s_aqueued;
ndspWaveBuf s_wb[NBUF];
s16 *s_wdata[NBUF];
double s_wpts[NBUF];
int s_rate = 48000;
float s_volume = 0.8f;

// clock
volatile float s_clock_pub;
double s_clock_last;
u64 s_wall_start, s_pause_start, s_pause_acc;
double s_clock_base;

// seeking: the main thread bumps s_seek_gen, decoder threads reposition then acknowledge it
volatile int s_seek_gen, s_vgen_ack, s_agen_ack;
volatile float s_seek_to;
volatile bool s_seeking, s_seek_first;
bool s_seek_paused;

void ffLock() { LightLock_Lock(&s_ffLock); }
void ffUnlock() { LightLock_Unlock(&s_ffLock); }

Thread makeThread(ThreadFunc fn, void *arg, size_t stack, s32 prio, int core) {
	Thread t = nullptr;
	if (core >= 0) {
		t = threadCreate(fn, arg, stack, prio, core, false);
	}
	if (!t) {
		t = threadCreate(fn, arg, stack, prio, -2, false);
	}
	if (!t) {
		t = threadCreate(fn, arg, stack, prio + 1, -2, false);
	}
	if (!t) {
		Logger::log("[Media] threadCreate failed (stack %uK)", (unsigned)(stack / 1024));
	}
	return t;
}

void setError(const std::string &msg) {
	if (!s_stop) {
		snprintf(s_error, sizeof(s_error), "%s", msg.c_str());
		__sync_synchronize();
		Logger::log("[Media] %s", msg.c_str());
		s_status = PlayerStatus::ERROR;
		Utils::requestRedraw();
	}
}

// ---- cache ------------------------------------------------------------------------------------

std::string cachePathFor(const std::string &url, const std::string &name) {
	// The CDN signs URLs with expiring query parameters: the key is the path alone.
	const std::string key = url.substr(0, url.find('?'));
	uint32_t h = 2166136261u;
	for (unsigned char c : key) {
		h = (h ^ c) * 16777619u;
	}
	std::string ext;
	const size_t dot = name.find_last_of('.');
	if (dot != std::string::npos && name.size() - dot <= 6) {
		ext = name.substr(dot);
	}
	char buf[96];
	snprintf(buf, sizeof(buf), "%s/%08lx%s", CACHE_DIR, (unsigned long)h, ext.c_str());
	return buf;
}

void trimCache(const std::string &keep) {
	DIR *dir = opendir(CACHE_DIR);
	if (!dir) {
		return;
	}
	struct Entry {
		std::string path;
		uint64_t size;
		time_t mtime;
	};
	std::vector<Entry> entries;
	uint64_t total = 0;
	while (struct dirent *e = readdir(dir)) {
		if (e->d_name[0] == '.') {
			continue;
		}
		std::string p = std::string(CACHE_DIR) + "/" + e->d_name;
		struct stat st;
		if (stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
			entries.push_back({p, (uint64_t)st.st_size, st.st_mtime});
			total += (uint64_t)st.st_size;
		}
	}
	closedir(dir);
	std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) { return a.mtime < b.mtime; });
	for (const Entry &e : entries) {
		if (total <= CACHE_LIMIT) {
			break;
		}
		if (e.path != keep) {
			remove(e.path.c_str());
			total -= e.size;
		}
	}
}

// ---- progressive source ------------------------------------------------------------------------
//
// As Red3D, playback starts while the file downloads. Discord attachments are whole MP4/WebM/OGG files,
// often with the MP4 index (moov) at the end, so the download is not a simple stream: it goes into a file
// on the SD card (the cache) that FFmpeg reads at any offset, and a byte FFmpeg wants far from what is
// being downloaded restarts the download there (HTTP Range). A read just ahead of the download waits for it.

constexpr uint64_t LOOKAHEAD = 2ull * 1024 * 1024; // a read this close past the download waits for it
constexpr uint64_t NONE = ~0ull;

struct Span {
	uint64_t a, b; // [a, b)
};

struct Cache {
	std::string url, part;
	LightLock lock;      // everything below
	CondVar cv;          // a span grew, the transfer stopped, or it failed
	std::vector<Span> have;
	uint64_t total = 0;  // 0 while unknown
	bool complete = false;
	bool failed = false;
	bool active = false; // a transfer runs (from segStart, now at head)
	uint64_t segStart = 0, head = 0;
	int64_t want = -1;   // a reader needs this offset: the next transfer starts there
	uint64_t hint = 0;   // where readers last waited: the next transfer prefers what is missing after it
	std::atomic<bool> abortCur{false};
	bool noRange = false;   // the server ignores Range: one download from the start, readers just wait
	bool fromCache = false; // a complete file from an earlier play
	LightLock fileLock;  // the one FILE* below, shared by the download and both readers
	FILE *f = nullptr;
	Thread thread = nullptr;
};
Cache s_cache;

// (cache lock held)
void addSpan(uint64_t a, uint64_t b) {
	std::vector<Span> &h = s_cache.have;
	h.push_back({a, b});
	std::sort(h.begin(), h.end(), [](const Span &x, const Span &y) { return x.a < y.a; });
	std::vector<Span> merged;
	for (const Span &s : h) {
		if (!merged.empty() && s.a <= merged.back().b) {
			merged.back().b = std::max(merged.back().b, s.b);
		} else {
			merged.push_back(s);
		}
	}
	h.swap(merged);
}

uint64_t availableFrom(uint64_t pos) {
	for (const Span &s : s_cache.have) {
		if (s.a <= pos && pos < s.b) {
			return s.b - pos;
		}
	}
	return 0;
}

uint64_t firstMissing(uint64_t from) {
	uint64_t cur = from;
	for (const Span &s : s_cache.have) {
		if (s.b <= cur) {
			continue;
		}
		if (s.a > cur) {
			break;
		}
		cur = s.b;
	}
	if (s_cache.total > 0 && cur >= s_cache.total) {
		return NONE;
	}
	return cur;
}

uint64_t haveBytes() {
	uint64_t n = 0;
	for (const Span &s : s_cache.have) {
		n += s.b - s.a;
	}
	return n;
}

void cacheThread(void *) {
	Cache &c = s_cache;
	int failures = 0;
	uint64_t wpos = NONE; // where the FILE* stands after the last write
	while (!s_stop) {
		LightLock_Lock(&c.lock);
		uint64_t start;
		if (c.noRange) {
			start = c.total > 0 && c.head >= c.total ? NONE : 0;
		} else if (c.want >= 0) {
			start = (uint64_t)c.want;
			c.want = -1;
		} else {
			start = firstMissing(c.hint);
			if (start == NONE) {
				start = firstMissing(0);
			}
		}
		if (start == NONE || (c.total > 0 && start >= c.total)) {
			c.complete = true;
			CondVar_Broadcast(&c.cv);
			LightLock_Unlock(&c.lock);
			Logger::log("[Media] download complete (%llu bytes)", (unsigned long long)c.total);
			break;
		}
		c.abortCur = false;
		c.segStart = c.head = start;
		c.active = true; // readers wait for it instead of asking again
		LightLock_Unlock(&c.lock);

		bool ours = false; // stopped on purpose (another offset, or bytes already there)
		bool writeFailed = false;
		const Network::HttpResponse r = Network::streamGet(
		    c.url, start,
		    [&](uint64_t from, uint64_t total) {
			    LightLock_Lock(&c.lock);
			    if (total > 0) {
				    c.total = total;
			    }
			    if (from != start) {
				    c.noRange = true;
			    }
			    c.segStart = c.head = from;
			    LightLock_Unlock(&c.lock);
			    return true;
		    },
		    [&](const void *data, size_t len) {
			    if (s_stop || c.abortCur) {
				    ours = true;
				    return false;
			    }
			    LightLock_Lock(&c.lock);
			    const uint64_t at = c.head;
			    LightLock_Unlock(&c.lock);
			    LightLock_Lock(&c.fileLock);
			    bool ok = wpos == at || fseeko(c.f, (off_t)at, SEEK_SET) == 0;
			    ok = ok && fwrite(data, 1, len, c.f) == len;
			    wpos = ok ? at + len : NONE;
			    LightLock_Unlock(&c.fileLock);
			    if (!ok) {
				    writeFailed = true;
				    return false;
			    }
			    LightLock_Lock(&c.lock);
			    addSpan(at, at + len);
			    c.head = at + len;
			    // Ran into bytes already there: this transfer is done, the next one fills another gap.
			    const bool done = !c.noRange && availableFrom(c.head) > 0;
			    CondVar_Broadcast(&c.cv);
			    LightLock_Unlock(&c.lock);
			    if (done) {
				    ours = true;
			    }
			    return !done;
		    },
		    &c.abortCur);

		LightLock_Lock(&c.lock);
		c.active = false;
		if (r.success && c.total == 0 && c.segStart == 0) {
			c.total = c.head; // no Content-Length: the end of the body is the end of the file
		}
		CondVar_Broadcast(&c.cv);
		LightLock_Unlock(&c.lock);
		if (s_stop) {
			break;
		}
		if (writeFailed) {
			Logger::log("[Media] SD card write failed");
			failures = 99;
		} else if (ours || r.success) {
			failures = 0;
			continue;
		} else {
			Logger::log("[Media] download from %llu: %ld %s", (unsigned long long)start, r.statusCode, r.error.c_str());
			if (r.statusCode == 416) { // asked past the end: the size is known by now or never will be
				LightLock_Lock(&c.lock);
				if (c.total == 0) {
					c.total = start;
				}
				LightLock_Unlock(&c.lock);
				continue;
			}
		}
		if (++failures >= 5 || (r.statusCode >= 400 && r.statusCode < 500)) {
			LightLock_Lock(&c.lock);
			c.failed = true;
			CondVar_Broadcast(&c.cv);
			LightLock_Unlock(&c.lock);
			snprintf(s_dlError, sizeof(s_dlError), "%s",
			         r.statusCode ? ("Download failed (HTTP " + std::to_string(r.statusCode) + ")").c_str()
			                      : ("Download failed (" + r.error + ")").c_str());
			break;
		}
		svcSleepThread(700 * MS); // a dropped connection: carry on from where it stopped
	}
}

// Opens the source: the complete cached file, or a new .part file that cacheThread fills.
bool cacheOpen() {
	Cache &c = s_cache;
	LightLock_Init(&c.lock);
	LightLock_Init(&c.fileLock);
	CondVar_Init(&c.cv);
	c.url = s_url;
	c.part = s_path + ".part";
	c.have.clear();
	c.total = 0;
	c.complete = c.failed = c.active = c.noRange = false;
	c.segStart = c.head = 0;
	c.want = -1;
	c.hint = 0;
	c.abortCur = false;
	c.thread = nullptr;
	const uint64_t size = Network::fileSize(s_path);
	c.fromCache = size > 0;
	if (c.fromCache) {
		c.f = fopen(s_path.c_str(), "rb");
		if (!c.f) {
			return false;
		}
		c.total = size;
		c.have.push_back({0, size});
		c.complete = true;
	} else {
		c.f = fopen(c.part.c_str(), "w+b");
		if (!c.f) {
			return false;
		}
		setvbuf(c.f, nullptr, _IOFBF, 64 * 1024);
		s32 prio = 0x30;
		svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
		c.thread = makeThread(cacheThread, nullptr, 128 * 1024, prio + 1, -2); // TLS: a roomy stack
		if (!c.thread) {
			fclose(c.f);
			c.f = nullptr;
			remove(c.part.c_str());
			return false;
		}
	}
	return true;
}

// After the decoders stopped: the download stops too, and a complete file is kept for next time.
void cacheClose() {
	Cache &c = s_cache;
	c.abortCur = true;
	if (c.thread) {
		LightLock_Lock(&c.lock);
		CondVar_Broadcast(&c.cv);
		LightLock_Unlock(&c.lock);
		threadJoin(c.thread, U64_MAX);
		threadFree(c.thread);
		c.thread = nullptr;
	}
	bool closedOk = true;
	if (c.f) {
		closedOk = fclose(c.f) == 0;
		c.f = nullptr;
	}
	if (!c.fromCache && !c.part.empty()) {
		if (c.complete && closedOk && !c.failed) {
			remove(s_path.c_str());
			rename(c.part.c_str(), s_path.c_str());
		} else {
			remove(c.part.c_str());
		}
	}
	c.part.clear();
	c.have.clear();
}

// One reader per track: its own position in the shared file.
struct FileSrc {
	uint64_t pos = 0;
};

int fileRead(void *opaque, uint8_t *out, int want) {
	auto *r = static_cast<FileSrc *>(opaque);
	Cache &c = s_cache;
	size_t n = 0;
	LightLock_Lock(&c.lock);
	while (!s_stop) {
		if (c.total > 0 && r->pos >= c.total) {
			break;
		}
		const uint64_t avail = availableFrom(r->pos);
		if (avail > 0) {
			n = (size_t)std::min<uint64_t>((uint64_t)want, avail);
			break;
		}
		if (c.failed || c.complete) {
			break;
		}
		c.hint = r->pos;
		const bool coming = c.active && r->pos >= c.segStart && r->pos < c.head + LOOKAHEAD;
		if (c.active && !coming && !c.noRange && c.want != (int64_t)r->pos) {
			c.want = (int64_t)r->pos; // far from the download: restart it here
			c.abortCur = true;
		}
		CondVar_WaitTimeout(&c.cv, &c.lock, 50 * MS);
	}
	const bool failed = c.failed;
	LightLock_Unlock(&c.lock);
	if (n == 0) {
		return failed && !s_stop ? AVERROR(EIO) : AVERROR_EOF;
	}
	LightLock_Lock(&c.fileLock);
	size_t got = 0;
	if (fseeko(c.f, (off_t)r->pos, SEEK_SET) == 0) {
		got = fread(out, 1, n, c.f);
	}
	LightLock_Unlock(&c.fileLock);
	if (got == 0) {
		return AVERROR(EIO);
	}
	r->pos += got;
	return (int)got;
}

int64_t fileSeek(void *opaque, int64_t off, int whence) {
	auto *r = static_cast<FileSrc *>(opaque);
	Cache &c = s_cache;
	whence &= ~AVSEEK_FORCE;
	LightLock_Lock(&c.lock);
	// The size comes with the first reply: wait for it a little (FFmpeg asks once, early).
	for (int i = 0; i < 200 && c.total == 0 && !c.failed && !c.complete && !s_stop; i++) {
		CondVar_WaitTimeout(&c.cv, &c.lock, 50 * MS);
	}
	const int64_t total = (int64_t)c.total;
	LightLock_Unlock(&c.lock);
	if (whence == AVSEEK_SIZE) {
		return total > 0 ? total : -1;
	}
	int64_t to = off;
	if (whence == SEEK_CUR) {
		to += (int64_t)r->pos;
	} else if (whence == SEEK_END) {
		if (total <= 0) {
			return -1;
		}
		to += total;
	}
	if (to < 0 || (total > 0 && to > total)) {
		return -1;
	}
	r->pos = (uint64_t)to;
	return to;
}

struct Track {
	FileSrc src;
	AVFormatContext *fmt = nullptr;
	AVIOContext *avio = nullptr;
	AVCodecContext *dec = nullptr;
	AVPacket *pkt = nullptr;
	AVFrame *frm = nullptr;
	int idx = -1;
	double tb = 0;
};

void trackClose(Track &t) {
	av_frame_free(&t.frm);
	av_packet_free(&t.pkt);
	Utils::MemVideo::lockFFmpeg();
	avcodec_free_context(&t.dec);
	Utils::MemVideo::unlockFFmpeg();
	if (t.fmt) {
		avformat_close_input(&t.fmt);
	}
	if (t.avio) {
		av_freep(&t.avio->buffer);
		avio_context_free(&t.avio);
	}
	t.src.pos = 0;
	t.idx = -1;
}

// Returns false if the file cannot be read or has no stream of this type (*missing is then true).
bool trackOpen(Track &t, AVMediaType type, bool *missing) {
	*missing = false;
	t.src.pos = 0;
	unsigned char *iobuf = (unsigned char *)av_malloc(32 * 1024);
	if (!iobuf) {
		return false;
	}
	t.avio = avio_alloc_context(iobuf, 32 * 1024, 0, &t.src, fileRead, nullptr, fileSeek);
	if (!t.avio) {
		av_free(iobuf);
		return false;
	}
	t.fmt = avformat_alloc_context();
	if (!t.fmt) {
		return false;
	}
	t.fmt->pb = t.avio;
	t.fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
	int rc = avformat_open_input(&t.fmt, nullptr, nullptr, nullptr);
	if (rc < 0) {
		Logger::log("[Media] avformat_open_input: %d", rc);
		t.fmt = nullptr; // freed by FFmpeg on failure
		return false;
	}
	t.idx = av_find_best_stream(t.fmt, type, -1, -1, nullptr, 0);
	// MP4 and WebM headers say everything: probing the stream (reading ahead) is only for the others.
	bool incomplete = t.idx < 0;
	for (unsigned i = 0; i < t.fmt->nb_streams && !incomplete; i++) {
		const AVCodecParameters *p = t.fmt->streams[i]->codecpar;
		incomplete = (p->codec_type == AVMEDIA_TYPE_VIDEO && p->width <= 0) ||
		             (p->codec_type == AVMEDIA_TYPE_AUDIO && p->sample_rate <= 0);
	}
	if (incomplete) {
		t.fmt->probesize = 512 * 1024;
		if (avformat_find_stream_info(t.fmt, nullptr) < 0) {
			Logger::log("[Media] avformat_find_stream_info failed");
		}
		t.idx = av_find_best_stream(t.fmt, type, -1, -1, nullptr, 0);
	}
	if (t.idx < 0) {
		*missing = true;
		return false;
	}
	AVStream *st = t.fmt->streams[t.idx];
	t.tb = av_q2d(st->time_base);
	const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
	if (!codec) {
		Logger::log("[Media] no decoder for codec %d", (int)st->codecpar->codec_id);
		return false;
	}
	t.dec = avcodec_alloc_context3(codec);
	if (!t.dec || avcodec_parameters_to_context(t.dec, st->codecpar) < 0) {
		return false;
	}
	t.dec->thread_count = 1;
	if (type == AVMEDIA_TYPE_VIDEO) {
		// As Red3D (video_quality "auto"): the smaller side of the picture is at most 360 on a New 3DS, 270 on an
		// Old one (220 with Settings > Console > Low video quality). Red3D picks a rendition under that limit; an
		// attachment has one only, so a bigger video is not played (a stream of key frames or a slideshow is not
		// a video): the file can still be saved to the SD card.
		const bool lowQuality = Config::getInstance().isLowVideoEnabled();
		const int limit = lowQuality ? 220 : (s_new3ds ? 360 : 270);
		const int vw = st->codecpar->width, vh = st->codecpar->height;
		s_tooBig = false;
		if (vw > 0 && vh > 0 && (std::min(vw, vh) > limit + 8 || std::max(vw, vh) > (limit + 8) * 2)) {
			s_tooBig = true;
			s_tooBigLimit = limit;
			s_srcW = vw;
			s_srcH = vh;
			Logger::log("[Media] video %dx%d is over this console's limit (%dp)", vw, vh, limit);
			return false;
		}
	}
	if (type == AVMEDIA_TYPE_VIDEO) {
		// Capped at 360p: a 400x240 screen shows no more, and the 3DS CPU can't decode much more in real time.
		// Up to 360p: normal. Up to 480p: lighter (no deblocking, non-reference frames dropped). Above:
		// key frames only (a picture every second or two, with the sound), said on screen.
		// Settings > Console can lower the cap to 240p (the screen's own height).
			const bool low = Config::getInstance().isLowVideoEnabled();
		// What each console decodes in software (FFmpeg, C code on the ARM11): an Old 3DS (268 MHz) follows a
		// 400x240 video, a New 3DS (804 MHz) about 360p. The 3DS screen is 400x240: more pixels show nothing more.
		const int cap = s_new3ds ? (low ? 432 * 240 : 640 * 368) : (low ? 320 * 180 : 432 * 240); // full decoding
		const int light = s_new3ds ? (low ? 640 * 368 : 960 * 540) : (low ? 432 * 240 : 640 * 368); // lighter
		const int pixels = st->codecpar->width * st->codecpar->height;
		s_baseSkip = AVDISCARD_DEFAULT;
		s_notice[0] = '\0';
		if (!s_new3ds || pixels > cap) {
			// The deblocking filter is ~30% of H.264 decoding time; on a 400x240 screen it is barely visible.
			t.dec->skip_loop_filter = AVDISCARD_ALL;
			t.dec->flags2 |= AV_CODEC_FLAG2_FAST;
		}
		if (pixels > cap) {
			s_baseSkip = AVDISCARD_NONREF;
		}
		// Never key frames only: a real video, even when the CPU can't follow every picture (a bigger video than
		// `light` shows fewer pictures a second, the late ones are dropped against the sound, and when the
		// picture falls more than a second behind, the decoder jumps to where the sound is: see pushFrame).
		(void)light;
		t.dec->skip_frame = s_baseSkip;
	}
	Utils::MemVideo::lockFFmpeg(); // the codecs' one-time set-up is not thread-safe (also used by the clip decoder and the voice video)
	rc = avcodec_open2(t.dec, codec, nullptr);
	Utils::MemVideo::unlockFFmpeg();
	if (rc < 0) {
		Logger::log("[Media] avcodec_open2 (%s): %d", codec->name, rc);
		return false;
	}
	t.pkt = av_packet_alloc();
	t.frm = av_frame_alloc();
	return t.pkt && t.frm;
}

bool trackOpenSafe(Track &t, AVMediaType type, bool *missing) {
	ffLock();
	const bool ok = trackOpen(t, type, missing);
	if (!ok) {
		trackClose(t);
	}
	ffUnlock();
	return ok;
}

void trackCloseSafe(Track &t) {
	ffLock();
	trackClose(t);
	ffUnlock();
}

// Repositions on the keyframe preceding `to` (seconds).
bool seekTrack(Track &t, double to) {
	avcodec_flush_buffers(t.dec);
	const int64_t ts = (int64_t)(to / t.tb);
	int rc = av_seek_frame(t.fmt, t.idx, ts, AVSEEK_FLAG_BACKWARD);
	if (rc < 0) {
		rc = av_seek_frame(t.fmt, t.idx, ts, AVSEEK_FLAG_BACKWARD | AVSEEK_FLAG_ANY);
	}
	if (rc < 0) {
		rc = av_seek_frame(t.fmt, t.idx, 0, AVSEEK_FLAG_BACKWARD);
	}
	return rc >= 0;
}

// ---- video ------------------------------------------------------------------------------------

// A pixel's index in the texture (Morton order inside 8x8 tiles) is the sum of one number per column and one
// per row: both are worked out once per video, so converting a picture costs an addition instead of a dozen
// bit operations per pixel.
int s_xtile[512];
int s_ytile[256];

void buildTileTables() {
	for (int x = 0; x < 512; x++) {
		s_xtile[x] = ((x >> 3) << 6) + ((x & 1) | ((x & 2) << 1) | ((x & 4) << 2));
	}
	for (int y = 0; y < 256; y++) {
		s_ytile[y] = (((y >> 3) * (s_tw >> 3)) << 6) + (((y & 1) << 1) | ((y & 2) << 2) | ((y & 4) << 3));
	}
}

// BT.601 (limited range) YUV -> RGB565 through tables: no multiplication and no clamping per pixel. Y brings the
// rounding; the clip tables turn (value >> 8) + 256 straight into a channel's bits in place.
int s_tabY[256], s_tabRV[256], s_tabBU[256], s_tabGU[256], s_tabGV[256];
u16 s_clipR[832], s_clipG[832], s_clipB[832];
bool s_yuvTablesReady;

inline int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

void buildYuvTables() {
	if (s_yuvTablesReady) {
		return;
	}
	for (int i = 0; i < 256; i++) {
		s_tabY[i] = 298 * (i - 16) + 128;
		s_tabRV[i] = 409 * (i - 128);
		s_tabBU[i] = 516 * (i - 128);
		s_tabGU[i] = -100 * (i - 128);
		s_tabGV[i] = -208 * (i - 128);
	}
	for (int i = 0; i < 832; i++) {
		const int c = clamp255(i - 256);
		s_clipR[i] = (u16)((c >> 3) << 11);
		s_clipG[i] = (u16)((c >> 2) << 5);
		s_clipB[i] = (u16)(c >> 3);
	}
	s_yuvTablesReady = true;
}

int s_mappedWidth; // the source width xmap below was made for (0: redo)

// YUV 4:2:0 -> tiled RGB565, nearest-neighbour scaled to s_dw x s_dh.
void convertFrame(const AVFrame *f, u16 *dst) {
	static int xmap[512];
	const int sw = f->width, sh = f->height;
	if (sw != s_mappedWidth) {
		for (int x = 0; x < s_dw; x++) {
			xmap[x] = x * sw / s_dw;
		}
		s_mappedWidth = sw;
	}
	for (int y = 0; y < s_dh; y++) {
		const int sy = y * sh / s_dh;
		const u8 *Y = f->data[0] + (size_t)sy * f->linesize[0];
		const u8 *U = f->data[1] + (size_t)(sy >> 1) * f->linesize[1];
		const u8 *V = f->data[2] + (size_t)(sy >> 1) * f->linesize[2];
		u16 *row = dst + s_ytile[y];
		for (int x = 0; x < s_dw; x++) {
			const int sx = xmap[x];
			const int yy = s_tabY[Y[sx]];
			const int u = U[sx >> 1], v = V[sx >> 1];
			row[s_xtile[x]] = (u16)(s_clipR[((yy + s_tabRV[v]) >> 8) + 256] |
			                        s_clipG[((yy + s_tabGU[u] + s_tabGV[v]) >> 8) + 256] |
			                        s_clipB[((yy + s_tabBU[u]) >> 8) + 256]);
		}
	}
}

int nextPow2(int v) {
	int p = 8;
	while (p < v) {
		p <<= 1;
	}
	return p;
}

bool setupDims(int w, int h) {
	if (w <= 0 || h <= 0) {
		return false;
	}
	s_srcW = w;
	s_srcH = h;
	float k = 400.0f / w;
	if (h * k > 240.0f) {
		k = 240.0f / h;
	}
	if (k > 1.0f) {
		k = 1.0f; // the GPU scales small videos up itself
	}
	s_dw = std::max(2, (int)(w * k));
	s_dh = std::max(2, (int)(h * k));
	s_tw = nextPow2(s_dw);
	s_th = nextPow2(s_dh);
	buildTileTables();
	buildYuvTables();
	s_mappedWidth = 0;
	for (int i = 0; i < VQ; i++) {
		s_vq[i] = (u16 *)calloc((size_t)s_tw * s_th, sizeof(u16));
		if (!s_vq[i]) {
			return false;
		}
	}
	__sync_synchronize();
	s_dims_ready = true;
	return true;
}

void pushFrame(Track &t, int gen, double skipUntil) {
	AVFrame *f = t.frm;
	const int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
	const double pts = ts != AV_NOPTS_VALUE ? ts * t.tb : 0;

	if (gen != s_seek_gen) {
		return;
	}
	if (pts < skipUntil) {
		t.dec->skip_frame = std::max(s_baseSkip, AVDISCARD_NONREF);
		return;
	}
	const bool playing = s_status == PlayerStatus::PLAYING;
	// A decoder too slow for this video falls further behind the sound every second. Past a second the pictures it
	// still has to decode are of the past: the thread jumps to where the sound is (videoThread) and goes on from
	// there, instead of showing the past more and more slowly.
	if (playing && pts < s_clock_pub - 1.0) {
		s_resyncWanted = true;
	}
	if (playing && pts < s_clock_pub - 0.12 && s_vq_n > 0) {
		// Late against the audio clock while pictures are waiting: drop this one and lighten decoding. (With nothing
		// waiting, a late picture is better shown than dropped, or a slow decoder never shows anything.)
		t.dec->skip_frame = std::max(s_baseSkip, AVDISCARD_NONREF);
		return;
	}
	t.dec->skip_frame = s_baseSkip;
	if ((f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) || !f->data[0] || !f->data[1] ||
	    !f->data[2] || f->width <= 0 || f->height <= 0) {
		if (s_status != PlayerStatus::ERROR) {
			setError("Unsupported video format (pix_fmt " + std::to_string(f->format) + ")");
		}
		return;
	}

	LightLock_Lock(&s_vq_lock);
	while (s_vq_n == VQ && !s_stop && gen == s_seek_gen) {
		CondVar_WaitTimeout(&s_vq_cv, &s_vq_lock, 20 * MS);
	}
	if (s_stop || gen != s_seek_gen) {
		LightLock_Unlock(&s_vq_lock);
		return;
	}
	const int slot = (s_vq_r + s_vq_n) % VQ;
	LightLock_Unlock(&s_vq_lock);

	convertFrame(f, s_vq[slot]); // free slot: nobody else touches it

	LightLock_Lock(&s_vq_lock);
	if (gen == s_seek_gen && s_vq_n < VQ && slot == (s_vq_r + s_vq_n) % VQ) {
		s_vq_pts[slot] = pts;
		s_vq_n++;
	}
	LightLock_Unlock(&s_vq_lock);
}

void audioThread(void *);

// Downloads the file, starts the audio thread and decodes video until closed.
void videoThread(void *) {
	Track t;
	bool missing = false;

	trimCache(s_path);
	Utils::requestRedraw();

	if (s_ndspOk) {
		s_athread = makeThread(audioThread, nullptr, 64 * 1024, 0x2F, -2);
	}
	if (!s_athread) {
		s_audio_state = 2;
		s_adone = true;
	}

	if (!trackOpenSafe(t, AVMEDIA_TYPE_VIDEO, &missing)) {
		s_hasVideo = false;
		s_videoChecked = true;
		s_vdone = true;
		if (!missing) {
			if (s_tooBig) {
				char msg[120];
				snprintf(msg, sizeof(msg), "Too big for this console (%dx%d, up to %dp). X: save the file", (int)s_srcW,
				         (int)s_srcH, s_tooBigLimit);
				setError(msg);
				s_stop = true; // no point in downloading the rest of it: the audio, the download and this thread stop
				s_cache.abortCur = true;
				return;
			}
			setError(s_cache.failed ? std::string(s_dlError) : "Cannot play this video (format not supported)");
			return;
		}
		// Audio only: wait for the audio thread to tell whether it found anything.
		while (!s_stop && s_audio_state == 0) {
			svcSleepThread(10 * MS);
		}
		if (s_audio_state == 2 && !s_stop) {
			setError(s_ndspOk ? "Nothing playable in this file" : "No sound: sdmc:/3ds/dspfirm.cdc is missing");
		}
		return;
	}
	s_hasVideo = true;
	if (!setupDims(t.dec->width, t.dec->height)) {
		trackCloseSafe(t);
		s_videoChecked = true;
		setError("Not enough memory for this video");
		s_vdone = true;
		return;
	}
	s_videoChecked = true;
	if (t.fmt->duration > 0) {
		s_duration = t.fmt->duration / (double)AV_TIME_BASE;
	}
	Logger::log("[Media] video %dx%d (%s), shown %dx%d, %.1fs", t.dec->width, t.dec->height, t.dec->codec->name,
	            s_dw, s_dh, s_duration);

	int gen = s_seek_gen;
	s_vgen_ack = gen;
	double skipUntil = -1;
	bool eof = false;
	while (!s_stop) {
		if (gen != s_seek_gen) {
			gen = s_seek_gen;
			__sync_synchronize();
			const double to = s_seek_to;
			seekTrack(t, to);
			t.dec->skip_frame = s_baseSkip;
			skipUntil = to - 0.02;
			eof = false;
			s_vdone = false;
			__sync_synchronize();
			s_vgen_ack = gen;
		}
		// More than a second behind the sound: forward to the next key frame after where the sound is (not back to
		// the previous one: a slow decoder would never get through the pictures in between). At most every 2.5 s.
		if (s_resyncWanted) {
			s_resyncWanted = false;
			const u64 now = osGetTime();
			if (!eof && now - s_lastResync > 2500) {
				s_lastResync = now;
				const double to = s_clock_pub + 0.1;
				avcodec_flush_buffers(t.dec);
				if (av_seek_frame(t.fmt, t.idx, (int64_t)(to / t.tb), 0) < 0) {
					seekTrack(t, to);
				}
				t.dec->skip_frame = s_baseSkip;
				skipUntil = to - 0.02;
				Logger::log("[Media] picture behind the sound: on to %.1f s", to);
			}
		}
		if (eof) {
			svcSleepThread(20 * MS);
			continue;
		}
		if (av_read_frame(t.fmt, t.pkt) < 0) {
			avcodec_send_packet(t.dec, nullptr); // drain
			while (!s_stop && avcodec_receive_frame(t.dec, t.frm) == 0) {
				pushFrame(t, gen, skipUntil);
			}
			eof = true;
			if (gen == s_seek_gen) {
				s_vdone = true;
			}
			continue;
		}
		if (t.pkt->stream_index == t.idx && avcodec_send_packet(t.dec, t.pkt) >= 0) {
			while (!s_stop && gen == s_seek_gen && avcodec_receive_frame(t.dec, t.frm) == 0) {
				pushFrame(t, gen, skipUntil);
			}
		}
		av_packet_unref(t.pkt);
	}
	trackCloseSafe(t);
	s_vdone = true;
}

// ---- audio ------------------------------------------------------------------------------------

inline s16 f2s(float v) {
	const int s = (int)lrintf(v * 32767.0f);
	return (s16)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
}

void applyVolume() {
	float mix[12] = {0};
	mix[0] = mix[1] = s_volume;
	ndspChnSetMix(CH, mix);
}

void submitBuf(int i, int frames, double pts) {
	s_wb[i].data_pcm16 = s_wdata[i];
	s_wb[i].nsamples = frames;
	s_wb[i].looping = false;
	s_wpts[i] = pts;
	DSP_FlushDataCache(s_wdata[i], frames * 4);
	ndspChnWaveBufAdd(CH, &s_wb[i]);
	s_aqueued++;
}

bool bufferBusy(int i) { return s_wb[i].status == NDSP_WBUF_QUEUED || s_wb[i].status == NDSP_WBUF_PLAYING; }

void audioFail(Track &t) {
	trackCloseSafe(t);
	s_audio_state = 2;
	s_adone = true;
}

void audioThread(void *) {
	Track t;
	bool missing = false;
	if (!trackOpenSafe(t, AVMEDIA_TYPE_AUDIO, &missing)) {
		s_audio_state = 2;
		s_adone = true;
		return;
	}
	AVCodecContext *dc = t.dec;
	const int chans = dc->ch_layout.nb_channels;
	const AVSampleFormat sf = dc->sample_fmt;
	if (dc->sample_rate <= 0 || chans <= 0 ||
	    (sf != AV_SAMPLE_FMT_FLTP && sf != AV_SAMPLE_FMT_FLT && sf != AV_SAMPLE_FMT_S16P && sf != AV_SAMPLE_FMT_S16)) {
		Logger::log("[Media] unsupported audio: %d Hz, %d ch, fmt %d", dc->sample_rate, chans, (int)sf);
		audioFail(t);
		return;
	}
	s_rate = dc->sample_rate;
	for (int i = 0; i < NBUF; i++) {
		s_wdata[i] = (s16 *)linearAlloc(BUF_FRAMES * 4);
		if (!s_wdata[i]) {
			audioFail(t);
			return;
		}
	}
	if (s_duration <= 0 && t.fmt->duration > 0) {
		s_duration = t.fmt->duration / (double)AV_TIME_BASE;
	}
	memset(s_wb, 0, sizeof(s_wb));
	ndspChnReset(CH);
	ndspChnSetInterp(CH, NDSP_INTERP_LINEAR);
	ndspChnSetRate(CH, (float)s_rate);
	ndspChnSetFormat(CH, NDSP_FORMAT_STEREO_PCM16);
	applyVolume();
	ndspChnSetPaused(CH, true); // started by the main thread once the first frame is ready
	s_audio_state = 1;

	int cur = 0, fill = 0;
	double curPts = 0;
	bool eof = false;
	int gen = s_seek_gen;
	s_agen_ack = gen;
	double skipUntil = -1;
	while (!s_stop) {
		if (gen != s_seek_gen) {
			gen = s_seek_gen;
			__sync_synchronize();
			const double to = s_seek_to;
			ndspChnWaveBufClear(CH);
			svcSleepThread(5 * MS);
			for (int i = 0; i < NBUF; i++) {
				s_wb[i].status = NDSP_WBUF_DONE;
			}
			s_aqueued = 0;
			cur = fill = 0;
			seekTrack(t, to);
			skipUntil = to;
			curPts = to;
			eof = false;
			s_adone = false;
			__sync_synchronize();
			s_agen_ack = gen;
		}
		if (eof) {
			svcSleepThread(20 * MS);
			continue;
		}
		if (av_read_frame(t.fmt, t.pkt) < 0) {
			eof = true;
			avcodec_send_packet(dc, nullptr);
		} else {
			const bool ours = t.pkt->stream_index == t.idx && avcodec_send_packet(dc, t.pkt) >= 0;
			av_packet_unref(t.pkt);
			if (!ours) {
				continue;
			}
		}

		while (!s_stop && gen == s_seek_gen && avcodec_receive_frame(dc, t.frm) == 0) {
			AVFrame *f = t.frm;
			const double fpts = f->pts != AV_NOPTS_VALUE ? f->pts * t.tb : curPts;
			int i0 = 0;
			if (skipUntil >= 0) {
				const double lead = (skipUntil - fpts) * s_rate;
				if (lead >= f->nb_samples) {
					continue;
				}
				if (lead > 0) {
					i0 = (int)lead;
				}
				skipUntil = -1;
			}
			for (int i = i0; i < f->nb_samples && !s_stop && gen == s_seek_gen; i++) {
				if (fill == 0) {
					while (!s_stop && gen == s_seek_gen && bufferBusy(cur)) {
						svcSleepThread(3 * MS);
					}
					if (gen != s_seek_gen) {
						break;
					}
					curPts = fpts + (double)i / s_rate;
				}
				s16 l, r;
				switch (sf) {
				case AV_SAMPLE_FMT_FLTP:
					l = f2s(((float *)f->data[0])[i]);
					r = chans > 1 ? f2s(((float *)f->data[1])[i]) : l;
					break;
				case AV_SAMPLE_FMT_FLT:
					l = f2s(((float *)f->data[0])[i * chans]);
					r = chans > 1 ? f2s(((float *)f->data[0])[i * chans + 1]) : l;
					break;
				case AV_SAMPLE_FMT_S16P:
					l = ((s16 *)f->data[0])[i];
					r = chans > 1 ? ((s16 *)f->data[1])[i] : l;
					break;
				default:
					l = ((s16 *)f->data[0])[i * chans];
					r = chans > 1 ? ((s16 *)f->data[0])[i * chans + 1] : l;
					break;
				}
				s_wdata[cur][fill * 2] = l;
				s_wdata[cur][fill * 2 + 1] = r;
				if (++fill == BUF_FRAMES) {
					submitBuf(cur, fill, curPts);
					cur = (cur + 1) % NBUF;
					fill = 0;
				}
			}
		}
		if (eof && !s_stop && gen == s_seek_gen) {
			while (!s_stop && gen == s_seek_gen && fill > 0 && bufferBusy(cur)) {
				svcSleepThread(3 * MS);
			}
			if (!s_stop && gen == s_seek_gen && fill > 0) {
				submitBuf(cur, fill, curPts);
				cur = (cur + 1) % NBUF;
				fill = 0;
			}
			if (gen == s_seek_gen) {
				s_adone = true;
			}
		}
	}
	trackCloseSafe(t);
	s_adone = true;
}

// ---- clock ------------------------------------------------------------------------------------

double clockNow() {
	if (s_seeking) {
		return s_seek_to;
	}
	if (s_audio_state == 1) {
		for (int i = 0; i < NBUF; i++) {
			if (s_wb[i].status == NDSP_WBUF_PLAYING) {
				s_clock_last = s_wpts[i] + ndspChnGetSamplePos(CH) / (double)s_rate;
				break;
			}
		}
		return s_clock_last; // between two buffers the clock waits
	}
	if (!s_wall_start) {
		return s_clock_base;
	}
	const u64 now = osGetTime();
	const u64 paused = s_pause_acc + (s_status == PlayerStatus::PAUSED && s_pause_start ? now - s_pause_start : 0);
	return s_clock_base + (now - s_wall_start - paused) / 1000.0;
}

bool audioPlayingOrQueued() {
	for (int i = 0; i < NBUF; i++) {
		if (bufferBusy(i)) {
			return true;
		}
	}
	return false;
}

} // namespace

bool Player::available() { return true; }

void Player::setSoundAvailable(bool ok) { s_ndspOk = ok; }

bool Player::open(const std::string &url, const std::string &fileName, uint64_t sizeHint) {
	close();
	if (url.empty()) {
		return false;
	}
	if (!s_ffLockReady) {
		LightLock_Init(&s_ffLock);
		s_ffLockReady = true;
	}
	mkdir("sdmc:/3ds", 0777);
	mkdir("sdmc:/3ds/TriCord", 0777);
	mkdir("sdmc:/3ds/TriCord/cache", 0777);
	mkdir(CACHE_DIR, 0777);

	s_url = url;
	s_name = fileName;
	s_path = cachePathFor(url, fileName);
	s_sizeHint = sizeHint;
	s_error[0] = '\0';
	s_dlError[0] = '\0';
	s_duration = 0;
	s_hasVideo = s_videoChecked = false;
	s_srcW = s_srcH = 0;
	s_stop = false;
	s_vdone = s_adone = s_dims_ready = false;
	s_audio_state = 0;
	s_aqueued = 0;
	s_vq_r = s_vq_n = 0;
	s_clock_pub = 0;
	s_clock_last = 0;
	s_wall_start = s_pause_start = s_pause_acc = 0;
	s_clock_base = 0;
	s_seek_gen = s_vgen_ack = s_agen_ack = 0;
	s_seek_to = 0;
	s_seeking = s_seek_first = s_seek_paused = false;
	s_has_frame = false;
	LightLock_Init(&s_vq_lock);
	CondVar_Init(&s_vq_cv);
	s_open_ms = osGetTime();
	av_log_set_level(AV_LOG_QUIET);

	if (linearSpaceFree() < 512 * 1024) {
		snprintf(s_error, sizeof(s_error), "Not enough memory");
		s_status = PlayerStatus::ERROR;
		return false;
	}

	s_new3ds = Utils::System::isNew3DS();
	if (!cacheOpen()) {
		snprintf(s_error, sizeof(s_error), "Cannot write to the SD card");
		s_status = PlayerStatus::ERROR;
		return false;
	}
	s_status = PlayerStatus::LOADING;
	s32 prio = 0x30;
	svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
	// As Red3D: the decoder gets a core of its own. New 3DS: core 2. Old 3DS: core 1, lent by the system
	// (80% of it) while a video plays; on core 0 with the UI, decoding could not keep up.
	int core = 2;
	if (!s_new3ds) {
		core = R_SUCCEEDED(APT_SetAppCpuTimeLimit(80)) ? 1 : -2;
		s_cpuLimitRaised = core == 1;
	}
	s_vthread = makeThread(videoThread, nullptr, 192 * 1024, core == -2 ? prio + 1 : prio, core);
	if (!s_vthread) {
		cacheClose();
		snprintf(s_error, sizeof(s_error), "Cannot start the player");
		s_status = PlayerStatus::ERROR;
		return false;
	}
	Logger::log("[Media] open %s -> %s", fileName.c_str(), s_path.c_str());
	return true;
}

void Player::close() {
	if (s_status == PlayerStatus::IDLE && !s_vthread) {
		return;
	}
	s_stop = true;
	s_cache.abortCur = true;
	if (s_ndspOk) {
		ndspChnWaveBufClear(CH);
	}
	LightLock_Lock(&s_vq_lock);
	CondVar_Broadcast(&s_vq_cv);
	LightLock_Unlock(&s_vq_lock);

	if (s_vthread) {
		threadJoin(s_vthread, U64_MAX);
		threadFree(s_vthread);
		s_vthread = nullptr;
	}
	if (s_athread) {
		threadJoin(s_athread, U64_MAX);
		threadFree(s_athread);
		s_athread = nullptr;
	}
	cacheClose();
	if (s_cpuLimitRaised) {
		APT_SetAppCpuTimeLimit(30);
		s_cpuLimitRaised = false;
	}
	if (s_ndspOk) {
		ndspChnWaveBufClear(CH);
		svcSleepThread(20 * MS); // let the DSP release the buffers
		ndspChnReset(CH);
	}
	for (int i = 0; i < NBUF; i++) {
		if (s_wdata[i]) {
			linearFree(s_wdata[i]);
		}
		s_wdata[i] = nullptr;
	}
	memset(s_wb, 0, sizeof(s_wb));
	for (int i = 0; i < VQ; i++) {
		free(s_vq[i]);
		s_vq[i] = nullptr;
	}
	if (s_tex_ok) {
		s_tex_free_pending = true; // the GPU may still read it: freed on the next frame()
	}
	s_has_frame = false;
	s_dims_ready = false;
	s_status = PlayerStatus::IDLE;
}

void Player::frame() {
	if (s_tex_free_pending) {
		C3D_TexDelete(&s_tex);
		s_tex_ok = false;
		s_tex_free_pending = false;
	}
	const PlayerStatus st = s_status;
	if (st == PlayerStatus::IDLE || st == PlayerStatus::ERROR || st == PlayerStatus::DOWNLOADING) {
		return;
	}
	// The download gave up while playing: say why instead of stopping as if the video had ended.
	if (s_cache.failed && (st == PlayerStatus::LOADING || buffering())) {
		setError(s_dlError[0] ? s_dlError : "Download failed");
		return;
	}

	if (s_dims_ready && !s_tex_ok) {
		if (!C3D_TexInit(&s_tex, s_tw, s_th, GPU_RGB565)) {
			setError("Not enough video memory");
			return;
		}
		memset(s_tex.data, 0, (size_t)s_tw * s_th * 2);
		C3D_TexFlush(&s_tex);
		C3D_TexSetFilter(&s_tex, GPU_LINEAR, GPU_LINEAR);
		C3D_TexSetWrap(&s_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
		s_sub.width = (u16)s_dw;
		s_sub.height = (u16)s_dh;
		s_sub.left = 0.0f;
		s_sub.top = 1.0f;
		s_sub.right = (float)s_dw / s_tw;
		s_sub.bottom = 1.0f - (float)s_dh / s_th;
		s_img.tex = &s_tex;
		s_img.subtex = &s_sub;
		s_tex_ok = true;
	}

	// Start (also after a seek): first frame ready and a few audio buffers ahead.
	if (s_status == PlayerStatus::LOADING && s_videoChecked) {
		const int gen = s_seek_gen;
		const bool vready = !s_hasVideo || (s_vgen_ack == gen && (s_vq_n > 0 || s_vdone) && s_tex_ok);
		const bool aready =
		    s_audio_state == 2 || (s_audio_state == 1 && s_agen_ack == gen && (s_aqueued >= 3 || s_adone));
		if (vready && aready && (s_hasVideo || s_audio_state == 1)) {
			const u64 now = osGetTime();
			s_wall_start = now;
			s_pause_acc = 0;
			if (s_seeking && s_seek_paused) {
				s_pause_start = now;
				s_status = PlayerStatus::PAUSED;
			} else {
				if (s_audio_state == 1) {
					ndspChnSetPaused(CH, false);
				}
				s_pause_start = 0;
				s_status = PlayerStatus::PLAYING;
			}
			s_clock_last = s_seek_to;
			s_seeking = false;
		}
	}

	const double clock = clockNow();
	s_clock_pub = (float)clock;

	const bool first = !s_has_frame || s_seek_first;
	if (s_hasVideo && (s_status == PlayerStatus::PLAYING || (s_status == PlayerStatus::LOADING && !s_has_frame) ||
	                   s_seek_first)) {
		LightLock_Lock(&s_vq_lock);
		int chosen = -1;
		while (s_vq_n > 0 && (s_vq_pts[s_vq_r] <= clock + 0.015 || first)) {
			chosen = s_vq_r;
			s_vq_r = (s_vq_r + 1) % VQ;
			s_vq_n--;
			if (first) {
				break;
			}
		}
		if (chosen >= 0 && s_tex_ok) {
			memcpy(s_tex.data, s_vq[chosen], (size_t)s_tw * s_th * 2);
			C3D_TexFlush(&s_tex);
			s_has_frame = true;
			s_seek_first = false;
		}
		if (chosen >= 0) {
			CondVar_Broadcast(&s_vq_cv);
		}
		LightLock_Unlock(&s_vq_lock);
	}

	if (s_status == PlayerStatus::PLAYING && s_vdone && s_vq_n == 0 &&
	    (s_audio_state != 1 || (s_adone && !audioPlayingOrQueued()))) {
		s_status = PlayerStatus::ENDED;
	}
}

const C2D_Image *Player::image() { return (s_tex_ok && s_has_frame && !s_tex_free_pending) ? &s_img : nullptr; }
PlayerStatus Player::status() { return s_status; }
std::string Player::error() { return s_error; }
float Player::position() { return s_clock_pub; }
float Player::duration() { return (float)s_duration; }
bool Player::hasVideo() { return s_hasVideo; }
bool Player::hasAudio() { return s_audio_state == 1; }
bool Player::soundAvailable() { return s_ndspOk; }
int Player::videoWidth() { return s_srcW; }
int Player::videoHeight() { return s_srcH; }
std::string Player::notice() { return s_notice; }
float Player::volume() { return s_volume; }
// Only a file from an earlier play: the one being written is still open (X then downloads a copy).
std::string Player::cachedFile() { return s_cache.fromCache ? s_path : ""; }

int Player::downloadPercent() {
	if (s_status == PlayerStatus::IDLE) {
		return -1;
	}
	LightLock_Lock(&s_cache.lock);
	const uint64_t total = s_cache.total, have = haveBytes();
	const bool complete = s_cache.complete;
	LightLock_Unlock(&s_cache.lock);
	if (complete) {
		return 100;
	}
	return total > 0 ? (int)std::min<uint64_t>(100, have * 100 / total) : -1;
}

bool Player::buffering() {
	if (s_status == PlayerStatus::LOADING || s_status == PlayerStatus::DOWNLOADING) {
		return true;
	}
	if (s_status != PlayerStatus::PLAYING) {
		return false;
	}
	if (s_hasVideo && !s_vdone && s_vq_n == 0) {
		return true;
	}
	return s_audio_state == 1 && !s_adone && !audioPlayingOrQueued();
}

void Player::togglePause() {
	if (s_seeking) {
		s_seek_paused = !s_seek_paused;
		return;
	}
	if (s_status == PlayerStatus::PLAYING) {
		if (s_audio_state == 1) {
			ndspChnSetPaused(CH, true);
		}
		s_pause_start = osGetTime();
		s_status = PlayerStatus::PAUSED;
	} else if (s_status == PlayerStatus::PAUSED) {
		if (s_audio_state == 1) {
			ndspChnSetPaused(CH, false);
		}
		if (s_pause_start) {
			s_pause_acc += osGetTime() - s_pause_start;
		}
		s_pause_start = 0;
		s_status = PlayerStatus::PLAYING;
	} else if (s_status == PlayerStatus::ENDED) {
		seek(0); // replay without downloading again
	}
}

bool Player::canSeek() {
	const PlayerStatus st = s_status;
	return s_vthread && s_videoChecked && (s_dims_ready || s_audio_state == 1) &&
	       (st == PlayerStatus::PLAYING || st == PlayerStatus::PAUSED || st == PlayerStatus::ENDED ||
	        (st == PlayerStatus::LOADING && s_seeking));
}

void Player::seek(float to) {
	if (!canSeek()) {
		return;
	}
	if (s_duration > 0 && to > s_duration - 0.5f) {
		to = (float)s_duration - 0.5f;
	}
	if (to < 0) {
		to = 0;
	}
	const bool paused = s_status == PlayerStatus::PAUSED || (s_seeking && s_seek_paused);
	if (s_audio_state == 1) {
		ndspChnSetPaused(CH, true);
	}
	LightLock_Lock(&s_vq_lock);
	s_seek_to = to;
	s_seek_gen++;
	s_vq_n = 0;
	CondVar_Broadcast(&s_vq_cv);
	LightLock_Unlock(&s_vq_lock);

	s_clock_last = s_clock_base = to;
	s_clock_pub = to;
	s_seek_paused = paused;
	s_seek_first = true;
	s_seeking = true;
	s_open_ms = osGetTime();
	// Audio only: video "done" must not be taken from before the seek.
	if (!s_hasVideo) {
		s_vgen_ack = s_seek_gen;
	}
	s_status = PlayerStatus::LOADING;
}

void Player::seekBy(float delta) {
	const float base = s_seeking ? (float)s_seek_to : (float)s_clock_pub;
	seek(base + delta);
}

void Player::setVolume(float v) {
	s_volume = v < 0 ? 0 : v > 1 ? 1 : v;
	if (s_ndspOk && s_audio_state == 1) {
		applyVolume();
	}
}

void Player::shutdown() {
	close();
	if (s_tex_free_pending) {
		C3D_TexDelete(&s_tex);
		s_tex_free_pending = false;
		s_tex_ok = false;
	}
}

} // namespace Media

#else // !HAVE_FFMPEG

namespace Media {
namespace {
const std::string NO_FFMPEG = "This build has no media player";
}
bool Player::available() { return false; }
void Player::setSoundAvailable(bool) {}
bool Player::open(const std::string &, const std::string &, uint64_t) { return false; }
void Player::close() {}
void Player::frame() {}
const C2D_Image *Player::image() { return nullptr; }
PlayerStatus Player::status() { return PlayerStatus::IDLE; }
std::string Player::error() { return NO_FFMPEG; }
int Player::downloadPercent() { return -1; }
float Player::position() { return 0; }
float Player::duration() { return 0; }
bool Player::hasVideo() { return false; }
bool Player::hasAudio() { return false; }
bool Player::soundAvailable() { return false; }
int Player::videoWidth() { return 0; }
int Player::videoHeight() { return 0; }
std::string Player::notice() { return ""; }
bool Player::buffering() { return false; }
void Player::togglePause() {}
void Player::seek(float) {}
void Player::seekBy(float) {}
bool Player::canSeek() { return false; }
void Player::setVolume(float) {}
float Player::volume() { return 0; }
std::string Player::cachedFile() { return ""; }
void Player::shutdown() {}
} // namespace Media

#endif
