#ifndef CORE_NOTIFIER_SERVICE_H
#define CORE_NOTIFIER_SERVICE_H

#include <string>

// TriCord's side of the background notifier (notifier/, a Luma3DS sysmodule):
//   - installs romfs:/notifier/tcnotify.cxi as sdmc:/luma/sysmodules/0004013000DC0D02.cxi and starts it
//   - gives it the session (token, user, TriCord's title ID), encrypted with the console's own key
//   - tells it TriCord runs (heartbeat) so that it stays quiet meanwhile
//   - imports what it received while TriCord was closed into the notification center
namespace Core {

class NotifierService {
  public:
	enum class Status { OFF, RUNNING, NEEDS_LUMA_OPTION, NO_FILE, FAILED };

	static NotifierService &getInstance();

	void init();                                   // start of the app (after Config)
	void onReady(const std::string &token, const std::string &userId); // logged in
	void onLogout();
	void pump();                                   // main loop
	void shutdown();                               // end of the app
	void applySetting();                           // the setting changed
	Status status() const { return currentStatus; }

	// The hotkeys offered in the settings (none clashes with Rosalina, 3DS Achievements or 3DS Recorder).
	struct Hotkey {
		unsigned mask;    // KEY_* bits
		const char *name; // "L + R + Down"
	};
	static const Hotkey *hotkeys(int *count);
	static std::string hotkeyName(int index); // in the app's language
	static std::string currentHotkeyName();
	void writeHotkey();                       // hotkey.txt for the notifier
	// One or two lines for the Notifications screen: is it running, its last check (status.txt).
	std::string statusText();
	// A fake notification that the notifier delivers once TriCord is closed (LED, HOME Menu, list).
	void requestTest();
	// "Start with the console" (Luma starts the notifier at power-on, notifier_autostart.c).
	bool autostartOn() const;
	std::string setAutostart(bool on); // what to tell the user
	std::string takeAutostartNotice();  // once: why it was turned off since last time ("" if not)

  private:
	NotifierService() = default;
	bool install();
	void start();
	void importInbox();
	void writeHeartbeat();
	static std::string autostartReason(unsigned long res);

	Status currentStatus = Status::OFF;
	unsigned long launchResult = 0;
	unsigned long autostartOffReason = 0;
	bool updated = false; // install() wrote a new notifier
	bool readyDone = false;
	bool openListChecked = false;
	bool openListPending = false;
	unsigned long long openListSince = 0;
	unsigned long long lastBeat = 0;
	std::string sessionUser;
};

} // namespace Core

#endif // CORE_NOTIFIER_SERVICE_H
