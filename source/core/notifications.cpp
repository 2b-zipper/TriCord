#include "core/notifications.h"
#include "core/config.h"
#include "log.h"
#include "utils/redraw.h"
#include "utils/worker_thread.h"
#include <3ds.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>

namespace Core {

namespace {

constexpr size_t MAX_ENTRIES = 60;
constexpr u64 HOME_COOLDOWN_MS = 20000; // one HOME Menu notification per channel per 20 s
constexpr size_t TITLE_MAX = 32;        // NotificationHeader::title
constexpr size_t MESSAGE_MAX = 380;

std::mutex mtx;
std::condition_variable cv;
std::vector<NotificationEntry> list; // newest first
std::string viewing;
std::deque<NotificationEntry> homeQueue;
std::map<std::string, u64> lastHomePost;
bool ledWanted = false;
bool ledShown = false;
bool stopping = false;
Utils::WorkerThread worker;

bool ptmSysmOk = false;
bool ledLast = false;
u64 ledWrittenAt = 0;
bool newsOk = false;
bool ptmOk = false;
bool lcdOk = false;
bool backlightOff = false;
bool prevSleepAllowed = true;
bool pocketApplied = false;
u64 lastShellCheck = 0;
u64 programId = 0;

int countUnreadLocked() {
	return (int)std::count_if(list.begin(), list.end(), [](const NotificationEntry &e) { return !e.read; });
}

std::vector<u16> toUtf16(const std::string &s, size_t maxChars) {
	std::vector<u16> out(s.size() + 1, 0);
	const ssize_t n = utf8_to_utf16(out.data(), (const uint8_t *)s.c_str(), s.size());
	out.resize(n > 0 ? (size_t)n : 0);
	if (out.size() > maxChars) {
		out.resize(maxChars);
	}
	return out;
}

// "<:name:id>" / "<a:name:id>" -> ":name:", newlines -> spaces
std::string simplify(const std::string &in) {
	std::string out;
	for (size_t i = 0; i < in.size(); i++) {
		if (in[i] == '<' && i + 2 < in.size() && (in[i + 1] == ':' || (in[i + 1] == 'a' && in[i + 2] == ':'))) {
			const size_t nameStart = in.find(':', i) + 1;
			const size_t nameEnd = in.find(':', nameStart);
			const size_t close = nameEnd == std::string::npos ? std::string::npos : in.find('>', nameEnd);
			if (close != std::string::npos && close - i < 80) {
				out += ":" + in.substr(nameStart, nameEnd - nameStart) + ":";
				i = close;
				continue;
			}
		}
		out += (in[i] == '\n' || in[i] == '\r') ? ' ' : in[i];
	}
	return out;
}

std::string clip(const std::string &s, size_t maxBytes) {
	if (s.size() <= maxBytes) {
		return s;
	}
	size_t cut = maxBytes;
	while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) {
		cut--;
	}
	return s.substr(0, cut) + "...";
}

// The light, the way 3DS Recorder drives it: ptm:sysm SetInfoLEDPattern (the system's news module does
// the same; its sessions are shared) and only for a moment mcu::HWC when ptm refuses - mcu::HWC has a
// single session, and holding it (as before) failed whenever the HOME Menu, a battery patch or another
// module had it. Patterns played once are too fast to see (Recorder's measures): they all loop.
static void ledWrite(const InfoLedPattern &p) {
	if (ptmSysmOk) {
		u32 *ipc = getThreadCommandBuffer();
		ipc[0] = IPC_MakeHeader(0x801, 25, 0); // PTMSYSM:SetInfoLEDPattern
		memcpy(&ipc[1], &p, sizeof(p));
		Result rc = svcSendSyncRequest(*ptmSysmGetSessionHandle());
		if (R_SUCCEEDED(rc)) {
			rc = (Result)ipc[1];
		}
		if (R_SUCCEEDED(rc)) {
			ledWrittenAt = osGetTime();
			return;
		}
		Logger::log("[Notify] LED: ptm:sysm %08lX, trying mcu::HWC", (unsigned long)rc);
	}
	Handle session = 0;
	srvSetBlockingPolicy(true);
	Result res = srvGetServiceHandle(&session, "mcu::HWC");
	for (int i = 0; R_FAILED(res) && i < 3; i++) {
		svcSleepThread(2 * 1000 * 1000);
		res = srvGetServiceHandle(&session, "mcu::HWC");
	}
	srvSetBlockingPolicy(false);
	if (R_SUCCEEDED(res)) {
		u32 *ipc = getThreadCommandBuffer();
		ipc[0] = IPC_MakeHeader(0xA, 25, 0); // MCUHWC:SetInfoLedPattern
		memcpy(&ipc[1], &p, sizeof(p));
		res = svcSendSyncRequest(session);
		if (R_SUCCEEDED(res)) {
			res = (Result)ipc[1];
		}
		svcCloseHandle(session);
	}
	if (R_SUCCEEDED(res)) {
		ledWrittenAt = osGetTime();
	} else {
		Logger::log("[Notify] LED: mcu::HWC %08lX", (unsigned long)res);
	}
}

static void ledSolid(u8 r, u8 g, u8 b) {
	InfoLedPattern p;
	memset(&p, 0, sizeof(p));
	p.delay = 0x10;
	p.loopDelay = 0;
	memset(p.redPattern, r, 32);
	memset(p.greenPattern, g, 32);
	memset(p.bluePattern, b, 32);
	ledWrite(p);
}

// Slow blue breath: 32 steps of 8/16 s = 16 s, as 3DS Recorder's recording light.
static void ledBreath() {
	InfoLedPattern p;
	memset(&p, 0, sizeof(p));
	p.delay = 0x08;
	p.smoothing = 0x40;
	p.loopDelay = 0;
	for (u32 i = 0; i < 32; i++) {
		const u32 t = i <= 16 ? i : 32 - i;
		p.bluePattern[i] = (u8)(8 + t * 247 / 16);
		p.greenPattern[i] = (u8)(t * 40 / 16);
	}
	ledWrite(p);
}

} // namespace

Notifications &Notifications::getInstance() {
	static Notifications instance;
	return instance;
}

void Notifications::init() {
	if (initialized) {
		return;
	}
	initialized = true;
	ptmSysmOk = R_SUCCEEDED(ptmSysmInit());
	newsOk = R_SUCCEEDED(newsInit());
	ptmOk = R_SUCCEEDED(ptmuInit());
	lcdOk = R_SUCCEEDED(gspLcdInit());
	prevSleepAllowed = aptIsSleepAllowed();
	if (R_FAILED(APT_GetProgramID(&programId))) {
		programId = 0;
	}
	Logger::log("[Notify] LED %s, HOME notifications %s, lid %s, program %016llX", ptmSysmOk ? "ptm:sysm" : "mcu::HWC fallback",
	            newsOk ? "ok" : "unavailable", ptmOk ? "ok" : "unavailable", (unsigned long long)programId);
	{
		std::lock_guard<std::mutex> lock(mtx);
		stopping = false;
	}
	setLed(false); // a pattern left by a previous run (or a crash) stays on otherwise
	worker.start([this] { workerLoop(); }, 1, 16 * 1024);
	applySettings();
}

void Notifications::shutdown() {
	if (!initialized) {
		return;
	}
	{
		std::lock_guard<std::mutex> lock(mtx);
		stopping = true;
		cv.notify_all();
	}
	worker.join();
	setLed(false); // the MCU keeps a pattern after the app exits
	if (backlightOff && lcdOk) {
		GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTH);
	}
	aptSetSleepAllowed(prevSleepAllowed);
	if (ptmSysmOk) {
		ptmSysmExit();
	}
	if (newsOk) {
		newsExit();
	}
	if (ptmOk) {
		ptmuExit();
	}
	if (lcdOk) {
		gspLcdExit();
	}
	initialized = false;
}

void Notifications::changed() {
	unread = countUnreadLocked();
	ledWanted = unread.load() > 0 && Config::getInstance().isNotificationLedEnabled();
	gen++;
	cv.notify_all();
	Utils::requestRedraw();
}

bool Notifications::push(NotificationEntry entry, bool imported) {
	std::lock_guard<std::mutex> lock(mtx);
	const bool background = !foreground.load() || lidClosed.load();
	if (!imported && !background && !entry.channelId.empty() && entry.channelId == viewing) {
		return false; // already on screen
	}
	for (const NotificationEntry &e : list) {
		if (!entry.messageId.empty() && e.messageId == entry.messageId) {
			return false;
		}
	}
	entry.text = simplify(entry.text);
	if (entry.time == 0) {
		entry.time = time(nullptr);
	}
	list.insert(list.begin(), entry);
	if (list.size() > MAX_ENTRIES) {
		list.resize(MAX_ENTRIES);
	}
	if (!imported && background && Config::getInstance().isHomeNotificationsEnabled()) {
		homeQueue.push_back(entry);
	}
	changed();
	return true;
}

void Notifications::markChannelRead(const std::string &channelId) {
	std::lock_guard<std::mutex> lock(mtx);
	bool any = false;
	for (NotificationEntry &e : list) {
		if (e.channelId == channelId && !e.read) {
			e.read = true;
			any = true;
		}
	}
	if (any) {
		changed();
	}
}

void Notifications::markAllRead() {
	std::lock_guard<std::mutex> lock(mtx);
	for (NotificationEntry &e : list) {
		e.read = true;
	}
	changed();
}

void Notifications::clear() {
	std::lock_guard<std::mutex> lock(mtx);
	list.clear();
	changed();
}

std::vector<NotificationEntry> Notifications::entries() {
	std::lock_guard<std::mutex> lock(mtx);
	return list;
}

void Notifications::setViewingChannel(const std::string &channelId) {
	std::lock_guard<std::mutex> lock(mtx);
	viewing = channelId;
}

void Notifications::setForeground(bool fg) { foreground = fg; }

void Notifications::applySettings() {
	const bool pocket = Config::getInstance().isPocketModeEnabled();
	if (pocket != pocketApplied) {
		// Pocket mode: closing the lid does not put the console to sleep, so messages keep arriving.
		aptSetSleepAllowed(pocket ? false : prevSleepAllowed);
		pocketApplied = pocket;
	}
	std::lock_guard<std::mutex> lock(mtx);
	changed();
}

void Notifications::pump() {
	if (!initialized || !ptmOk) {
		return;
	}
	const u64 now = osGetTime();
	if (now - lastShellCheck < 250) {
		return;
	}
	lastShellCheck = now;
	u8 shell = 1;
	const bool closed = pocketApplied && R_SUCCEEDED(PTMU_GetShellState(&shell)) && shell == 0;
	if (closed != lidClosed.load()) {
		lidClosed = closed;
		Logger::log("[Notify] lid %s (pocket mode)", closed ? "closed" : "opened");
		// The screens are not needed with the lid closed: their backlight is most of the battery use.
		if (lcdOk) {
			if (closed) {
				GSPLCD_PowerOffBacklight(GSPLCD_SCREEN_BOTH);
			} else {
				GSPLCD_PowerOnBacklight(GSPLCD_SCREEN_BOTH);
			}
			backlightOff = closed;
		}
		Utils::requestRedraw();
	}
}

void Notifications::setLed(bool on) {
	if (on) {
		ledBreath();
	} else {
		ledSolid(0, 0, 0);
	}
}

void Notifications::postHome(const NotificationEntry &e) {
	if (!newsOk) {
		return;
	}
	const u64 now = osGetTime();
	auto it = lastHomePost.find(e.channelId);
	if (it != lastHomePost.end() && now - it->second < HOME_COOLDOWN_MS) {
		return; // a burst in one channel stays one notification
	}
	lastHomePost[e.channelId] = now;

	std::string title = e.author.empty() ? "TriCord" : e.author;
	std::string message = e.where.empty() ? "" : e.where + "\n";
	message += clip(e.text.empty() ? "..." : e.text, MESSAGE_MAX);
	message += "\n\nTriCord";
	const std::vector<u16> t = toUtf16(title, TITLE_MAX - 1);
	const std::vector<u16> m = toUtf16(message, 0x1780);
	if (R_FAILED(NEWS_AddNotification(t.data(), (u32)t.size(), m.data(), (u32)m.size(), nullptr, 0, false))) {
		Logger::log("[Notify] HOME notification refused");
		return;
	}
	// Point the notification at TriCord so the Notifications applet offers to open it
	// (needs news:s; with news:u only the text is shown).
	u32 total = 0;
	NotificationHeader header;
	if (programId && R_SUCCEEDED(NEWS_GetTotalNotifications(&total)) && total > 0 &&
	    R_SUCCEEDED(NEWS_GetNotificationHeader(total - 1, &header)) &&
	    memcmp(header.title, t.data(), t.size() * sizeof(u16)) == 0) { // really ours, not another app's
		header.processID = programId;
		header.jumpParam = 0;
		header.unread = true;
		NEWS_SetNotificationHeader(total - 1, &header);
	}
}

void Notifications::workerLoop() {
	for (;;) {
		std::deque<NotificationEntry> posts;
		bool want;
		{
			std::unique_lock<std::mutex> lock(mtx);
			// Wakes every 16 s too: the system may have replaced the light (Recorder's LedKeep).
			cv.wait_for(lock, std::chrono::seconds(16), [] { return stopping || !homeQueue.empty() || ledWanted != ledShown; });
			if (stopping) {
				return;
			}
			posts.swap(homeQueue);
			want = ledWanted;
			ledShown = ledWanted;
		}
		// HOME Menu notifications first: the system sets the light for them, ours goes on top afterwards.
		for (const NotificationEntry &e : posts) {
			postHome(e);
		}
		if (want != ledLast || !posts.empty() || (want && osGetTime() - ledWrittenAt >= 16000)) {
			setLed(want);
			ledLast = want;
		}
	}
}

} // namespace Core
