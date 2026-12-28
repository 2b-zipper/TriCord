#include "core/notifier_service.h"
#include "core/config.h"
#include "core/i18n.h"
#include "core/notifications.h"
#include "core/notifier_autostart.h"
#include "discord/discord_client.h"
#include "ui/screen_manager.h"
#include "log.h"
#include "utils/file_utils.h"
#include <3ds.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <sys/stat.h>
#include <vector>

namespace Core {

namespace {

constexpr u64 NOTIFIER_TITLE_ID = 0x0004013000DC0D02ULL;
constexpr const char *CXI_ROMFS = "romfs:/notifier/tcnotify.cxi";
constexpr const char *CXI_SD = "sdmc:/luma/sysmodules/0004013000DC0D02.cxi";
constexpr const char *DIR = "sdmc:/3ds/TriCord/notifier";
constexpr const char *SESSION = "sdmc:/3ds/TriCord/notifier/session.bin";
constexpr const char *INBOX = "sdmc:/3ds/TriCord/notifier/inbox.txt";
constexpr const char *HEARTBEAT = "sdmc:/3ds/TriCord/notifier/app_running";
constexpr const char *OFF_FLAG = "sdmc:/3ds/TriCord/notifier/off";
constexpr const char *HOTKEY_FILE = "sdmc:/3ds/TriCord/notifier/hotkey.txt";
constexpr const char *STATUS_FILE = "sdmc:/3ds/TriCord/notifier/status.txt";
constexpr const char *TEST_FILE = "sdmc:/3ds/TriCord/notifier/test";
constexpr const char *OPEN_LIST_FILE = "sdmc:/3ds/TriCord/notifier/open_list";

// "%up" etc. are the D-Pad directions, in the app's language. None of these holds all the buttons of
// Rosalina's L + Down + Select, 3DS Achievements' R + A + Left or 3DS Recorder's R + Select / X + Select.
const NotifierService::Hotkey HOTKEYS[] = {
    {KEY_L | KEY_R | KEY_DDOWN, "L + R + %down"},  {KEY_L | KEY_R | KEY_DUP, "L + R + %up"},
    {KEY_L | KEY_R | KEY_DLEFT, "L + R + %left"},  {KEY_L | KEY_R | KEY_DRIGHT, "L + R + %right"},
    {KEY_L | KEY_R | KEY_X, "L + R + X"},         {KEY_L | KEY_R | KEY_Y, "L + R + Y"},
    {KEY_SELECT | KEY_DUP, "Select + %up"},       {KEY_SELECT | KEY_Y, "Select + Y"},
};
constexpr int HOTKEY_COUNT = sizeof(HOTKEYS) / sizeof(HOTKEYS[0]);
constexpr u64 HEARTBEAT_MS = 30000;
constexpr u32 POLL_SECONDS = 30; // a mention or DM shows up within ~15-30 s (plus the TLS handshake)

void makeDirs() {
	mkdir("sdmc:/3ds", 0777);
	mkdir("sdmc:/3ds/TriCord", 0777);
	mkdir(DIR, 0777);
}

// As Config's accounts file: AES-CTR with the console-unique key, so the token never sits in clear on the SD
// card and only this console can read it (the notifier decrypts it the same way).
bool encryptToFile(const std::string &text, const char *path) {
	std::vector<u8> data(text.begin(), text.end());
	data.resize((data.size() + 15) & ~(size_t)15, 0);
	u8 iv[16] = {0};
	if (R_FAILED(PS_EncryptDecryptAes(data.size(), data.data(), data.data(), PS_ALGORITHM_CTR_ENC, PS_KEYSLOT_0D, iv))) {
		return false;
	}
	return Utils::File::writeFile(path, data);
}

std::vector<std::string> split(const std::string &s, char sep) {
	std::vector<std::string> out;
	size_t start = 0;
	for (size_t i = 0; i <= s.size(); i++) {
		if (i == s.size() || s[i] == sep) {
			out.push_back(s.substr(start, i - start));
			start = i + 1;
		}
	}
	return out;
}

} // namespace

NotifierService &NotifierService::getInstance() {
	static NotifierService instance;
	return instance;
}

bool NotifierService::install() {
	std::vector<unsigned char> wanted = Utils::File::readFileBinary(CXI_ROMFS);
	if (wanted.empty()) {
		Logger::log("[Notifier] not in this build (romfs:/notifier/tcnotify.cxi missing)");
		currentStatus = Status::NO_FILE;
		return false;
	}
	std::vector<unsigned char> current = Utils::File::readFileBinary(CXI_SD);
	if (current != wanted) {
		mkdir("sdmc:/luma", 0777);
		mkdir("sdmc:/luma/sysmodules", 0777);
		if (!Utils::File::writeFile(CXI_SD, wanted)) {
			Logger::log("[Notifier] cannot write %s", CXI_SD);
			currentStatus = Status::FAILED;
			return false;
		}
		Logger::log("[Notifier] installed %s (%u bytes)", CXI_SD, (unsigned)wanted.size());
		updated = true;
	}
	return true;
}

void NotifierService::start() {
	FS_ProgramInfo program;
	memset(&program, 0, sizeof(program));
	program.programId = NOTIFIER_TITLE_ID;
	program.mediaType = MEDIATYPE_NAND;
	Result res = pmAppInit();
	if (R_SUCCEEDED(res)) {
		if (updated) {
			// A new notifier was just written: the old one (if it runs) is asked to leave first, so the new
			// one starts now instead of at the next start of the console.
			const Result stop = PMAPP_TerminateTitle(NOTIFIER_TITLE_ID, 3000000000ULL);
			Logger::log("[Notifier] updated: old one stopped %08lX", (unsigned long)stop);
			updated = false;
		}
		res = PMAPP_LaunchTitle(&program, 0);
		// Just stopped: pm may still be tearing it down. A few more tries instead of leaving no notifier at all.
		for (int i = 0; i < 10 && R_FAILED(res) && (u32)res != 0xC8A05BF0; i++) {
			svcSleepThread(300 * 1000 * 1000LL);
			res = PMAPP_LaunchTitle(&program, 0);
		}
		pmAppExit();
	}
	// 0xC8A05BF0: already running.
	launchResult = (unsigned long)res;
	Logger::log("[Notifier] launch: %08lX", (unsigned long)res);
	if (R_SUCCEEDED(res) || (u32)res == 0xC8A05BF0) {
		currentStatus = Status::RUNNING;
		Logger::log("[Notifier] running");
	} else {
		// Luma only loads /luma/sysmodules with "Enable loading external FIRMs and modules".
		currentStatus = Status::NEEDS_LUMA_OPTION;
		Logger::log("[Notifier] launch failed: %08lX (Luma option off?)", (unsigned long)res);
	}
}

void NotifierService::init() {
	makeDirs();
	// "Start with the console" turned off since the last time (a start that failed, a system update).
	autostartOffReason = (unsigned long)Autostart_Check();
	if (autostartOffReason != 0) {
		Logger::log("[Notifier] start with the console was turned off: %08lX", autostartOffReason);
	}
	writeHotkey();
	writeHeartbeat();
	applySetting();
}

void NotifierService::applySetting() {
	if (!Config::getInstance().isBackgroundNotifierEnabled()) {
		// The notifier leaves when it sees this file, and forgets the session.
		Utils::File::writeFile(OFF_FLAG, std::string("off"));
		remove(SESSION);
		if (Autostart_On()) {
			Autostart_Disable(); // nothing to start with the console any more
		}
		currentStatus = Status::OFF;
		return;
	}
	remove(OFF_FLAG);
	if (install()) {
		start();
	}
	if (readyDone) {
		auto &client = Discord::DiscordClient::getInstance();
		readyDone = false;
		onReady(Config::getInstance().getToken(), client.getCurrentUser().id);
	}
}

void NotifierService::onReady(const std::string &token, const std::string &userId) {
	if (readyDone || token.empty() || userId.empty()) {
		return;
	}
	readyDone = true;
	importInbox();
	if (!Config::getInstance().isBackgroundNotifierEnabled()) {
		return;
	}
	u64 programId = 0;
	// A .3dsx runs inside a host title (Homebrew Launcher, or a game taken over): that ID is not TriCord's,
	// the notifier would think TriCord runs whenever the host does, and "open TriCord" would start the host.
	if (envIsHomebrew() || R_FAILED(APT_GetProgramID(&programId)) || (programId >> 32) != 0x00040000) {
		programId = 0;
	}
	char tid[24];
	snprintf(tid, sizeof(tid), "%016llX", (unsigned long long)programId);
	const std::string text = token + "\n" + userId + "\n" + tid + "\n" + std::to_string(POLL_SECONDS) + "\n";
	if (!encryptToFile(text, SESSION)) {
		Logger::log("[Notifier] cannot write the session");
	}
	sessionUser = userId;
}

void NotifierService::onLogout() {
	remove(SESSION);
	readyDone = false;
	sessionUser.clear();
}

void NotifierService::importInbox() {
	std::vector<unsigned char> raw = Utils::File::readFileBinary(INBOX);
	if (raw.empty()) {
		return;
	}
	std::string text(raw.begin(), raw.end());
	auto &client = Discord::DiscordClient::getInstance();
	std::string rewritten;
	int imported = 0;
	for (const std::string &line : split(text, '\n')) {
		std::vector<std::string> f = split(line, '\t');
		if (f.size() < 7) {
			continue;
		}
		// read \t message \t channel \t guild \t direct \t author \t text
		if (f[0] != "1") {
			NotificationEntry e;
			e.messageId = f[1];
			e.channelId = f[2];
			e.guildId = f[3];
			e.direct = f[4] == "1";
			e.author = f[5];
			e.text = f[6];
			e.mention = !e.direct;
			{
				std::lock_guard<std::recursive_mutex> lock(client.getMutex());
				if (const Discord::Channel *ch = client.getChannelPtr(e.channelId)) {
					if (!e.direct) {
						const Discord::Guild *g = client.getGuildPtr(e.guildId);
						e.where = "#" + ch->name + (g ? " - " + g->name : "");
					} else if (ch->type == 3) {
						e.where = ch->name;
					}
				}
			}
			// Received while TriCord was closed: new, but already shown in the HOME Menu.
			Notifications::getInstance().push(e, true);
			imported++;
		}
		f[0] = "1";
		for (size_t i = 0; i < f.size(); i++) {
			rewritten += f[i] + (i + 1 < f.size() ? "\t" : "\n");
		}
	}
	// Kept (as read) for the in-game list's history.
	Utils::File::writeFile(INBOX, rewritten);
	if (imported > 0) {
		Logger::log("[Notifier] %d notification(s) received while TriCord was closed", imported);
	}
}

void NotifierService::writeHeartbeat() {
	lastBeat = osGetTime();
	Utils::File::writeFile(HEARTBEAT, std::to_string(lastBeat));
}

void NotifierService::pump() {
	if (osGetTime() - lastBeat >= HEARTBEAT_MS) {
		writeHeartbeat();
	}
	auto &client = Discord::DiscordClient::getInstance();
	if (readyDone && client.isReady() && !sessionUser.empty() && client.getCurrentUser().id != sessionUser) {
		readyDone = false; // another account: a new session for the notifier
	}
	if (!readyDone) {
		if (client.isReady()) {
			onReady(Config::getInstance().getToken(), client.getCurrentUser().id);
		}
	}
	// The in-game / HOME Menu list asked to open TriCord on its notifications (A there).
	if (readyDone && !openListChecked) {
		openListChecked = true;
		std::vector<unsigned char> stamp = Utils::File::readFileBinary(OPEN_LIST_FILE);
		if (!stamp.empty()) {
			remove(OPEN_LIST_FILE);
			const unsigned long long at = strtoull(std::string(stamp.begin(), stamp.end()).c_str(), nullptr, 10);
			const unsigned long long now = osGetTime();
			openListPending = at <= now && now - at < 10ull * 60 * 1000;
			openListSince = now;
		}
	}
	// Once the server list is up (the login screen may still show right after READY), within 20 s.
	if (autostartOffReason != 0 && readyDone &&
	    UI::ScreenManager::getInstance().getCurrentType() == UI::ScreenType::GUILD_LIST) {
		UI::ScreenManager::getInstance().showToast(takeAutostartNotice());
	}
	if (openListPending) {
		auto &sm = UI::ScreenManager::getInstance();
		if (sm.getCurrentType() == UI::ScreenType::GUILD_LIST) {
			openListPending = false;
			sm.pushScreen(UI::ScreenType::NOTIFICATIONS);
		} else if (osGetTime() - openListSince > 20000) {
			openListPending = false;
		}
	}
}

void NotifierService::shutdown() {
	// The notifier takes over from here.
	remove(HEARTBEAT);
}

const NotifierService::Hotkey *NotifierService::hotkeys(int *count) {
	*count = HOTKEY_COUNT;
	return HOTKEYS;
}

std::string NotifierService::hotkeyName(int index) {
	if (index < 0 || index >= HOTKEY_COUNT) {
		index = 0;
	}
	std::string name = HOTKEYS[index].name;
	static const std::pair<const char *, const char *> WORDS[] = {
	    {"%down", "keys.down"}, {"%up", "keys.up"}, {"%left", "keys.left"}, {"%right", "keys.right"}};
	for (const auto &w : WORDS) {
		const size_t pos = name.find(w.first);
		if (pos != std::string::npos) {
			name.replace(pos, strlen(w.first), TR(w.second));
		}
	}
	return name;
}

std::string NotifierService::currentHotkeyName() { return hotkeyName(Config::getInstance().getNotifierHotkey()); }

void NotifierService::requestTest() {
	makeDirs();
	Utils::File::writeFile(TEST_FILE, std::string("test"));
}

std::string NotifierService::statusText() {
	char buf[200];
	switch (currentStatus) {
	case Status::OFF:
		return TR("notify.bg_off");
	case Status::NO_FILE:
	case Status::FAILED:
		return TR("notify.bg_failed");
	case Status::NEEDS_LUMA_OPTION:
		snprintf(buf, sizeof(buf), " (%08lX)", launchResult);
		return TR("notify.bg_luma") + buf;
	case Status::RUNNING:
		break;
	}
	// status.txt: "key=value" lines written by the notifier.
	std::vector<unsigned char> raw = Utils::File::readFileBinary(STATUS_FILE);
	std::string text(raw.begin(), raw.end());
	auto value = [&](const char *key) {
		const std::string k = std::string(key) + "=";
		const size_t pos = text.find(k);
		if (pos == std::string::npos) {
			return std::string();
		}
		const size_t end = text.find('\n', pos);
		return text.substr(pos + k.size(), end == std::string::npos ? std::string::npos : end - pos - k.size());
	};
	std::string line = Core::I18n::format(TR("notify.bg_running"), currentHotkeyName());
	const std::string result = value("last_result");
	const unsigned long long lastCheck = strtoull(value("last_check").c_str(), nullptr, 10);
	if (lastCheck > 0 && !result.empty() && result != "none") {
		const unsigned long long now = osGetTime();
		const unsigned long long minutes = now > lastCheck ? (now - lastCheck) / 60000 : 0;
		snprintf(buf, sizeof(buf), " - %s %llu min: %s (%s KB)", TR("notify.bg_last").c_str(), minutes,
		         TR("notify.bg_result." + result).c_str(), value("free_kb").c_str());
		line += buf;
	} else if (raw.empty()) {
		line += " - " + TR("notify.bg_not_seen");
	}
	return line;
}

void NotifierService::writeHotkey() {
	int index = Config::getInstance().getNotifierHotkey();
	if (index < 0 || index >= HOTKEY_COUNT) {
		index = 0;
	}
	char text[16];
	snprintf(text, sizeof(text), "%03X\n", HOTKEYS[index].mask);
	makeDirs();
	Utils::File::writeFile(HOTKEY_FILE, std::string(text));
}

} // namespace Core

namespace Core {

bool NotifierService::autostartOn() const { return Autostart_On(); }

std::string NotifierService::setAutostart(bool on) {
	Result res;
	if (on) {
		if (!Config::getInstance().isBackgroundNotifierEnabled()) {
			return TR("settings.autostart_needs_notifier");
		}
		makeDirs();
		if (!install()) {
			return TR("settings.autostart_failed") + " (cxi)";
		}
		res = Autostart_Enable();
	} else {
		res = Autostart_Disable();
	}
	if (R_SUCCEEDED(res)) {
		if (on && !Autostart_Usable()) {
			return TR("settings.autostart_luma");
		}
		return TR(on ? "settings.autostart_on" : "settings.autostart_off");
	}
	return autostartReason((unsigned long)res);
}

std::string NotifierService::autostartReason(unsigned long res) {
	char code[16];
	snprintf(code, sizeof(code), " (%08lX)", res);
	switch ((Result)res) {
	case AUTOSTART_OLD_LUMA:
		return TR("settings.autostart_old_luma");
	case AUTOSTART_NO_MODULES:
	case AUTOSTART_NO_PATCHING:
		return TR("settings.autostart_luma");
	case AUTOSTART_BOOT_FAILED:
		return TR("settings.autostart_boot_failed");
	case AUTOSTART_UPDATED:
		return TR("settings.autostart_updated");
	default:
		return TR("settings.autostart_failed") + code;
	}
}

std::string NotifierService::takeAutostartNotice() {
	if (autostartOffReason == 0) {
		return "";
	}
	const std::string text = autostartReason(autostartOffReason);
	autostartOffReason = 0;
	return text;
}

} // namespace Core
