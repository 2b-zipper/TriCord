#ifndef CORE_NOTIFICATIONS_H
#define CORE_NOTIFICATIONS_H

#include <atomic>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

// Notification center: what deserves a notification (decided by DiscordClient from the user's Discord
// notification settings) lands here, from the gateway thread.
//   - an inbox of the latest notifications (the "Notifications" screen of the hamburger menu)
//   - the notification LED pulses blue while something is unread (mcu::HWC, like 3DS Recorder / telegram-3ds)
//   - while TriCord is in the background (HOME Menu, lid closed with "pocket mode"), a HOME Menu notification
//     (news), which opens TriCord from the Notifications applet
// A dedicated thread does the LED and HOME Menu work: the main thread is blocked while the HOME Menu is shown,
// but the network threads keep receiving messages.
namespace Core {

struct NotificationEntry {
	std::string messageId;
	std::string channelId;
	std::string guildId;
	std::string author;
	std::string authorId;
	std::string authorAvatar;
	std::string authorDiscriminator;
	std::string where; // "#channel - Server", or empty for a DM
	std::string text;
	time_t time = 0;
	bool mention = false;
	bool direct = false;
	bool read = false;
};

class Notifications {
  public:
	static Notifications &getInstance();

	void init();
	void shutdown();

	// Any thread. Returns false when the notification was dropped (the channel is on screen).
	// imported: received by the background notifier while TriCord was closed (already shown in the HOME Menu).
	bool push(NotificationEntry entry, bool imported = false);

	void markChannelRead(const std::string &channelId);
	void markAllRead();
	void clear();
	std::vector<NotificationEntry> entries();
	int unreadCount() const { return unread.load(); }
	// Bumped on every change: screens refresh their copy when it moves.
	uint32_t generation() const { return gen.load(); }

	// The channel shown on screen (empty when none): its messages are not notified while TriCord is in front.
	void setViewingChannel(const std::string &channelId);

	// APT hooks: HOME Menu / sleep.
	void setForeground(bool fg);
	bool isForeground() const { return foreground.load(); }

	// Main thread, every frame: lid state for pocket mode, settings changes.
	void pump();
	// Lid closed with pocket mode on: the main loop stops drawing.
	bool shellClosed() const { return lidClosed.load(); }
	void applySettings();

  private:
	Notifications() = default;
	void workerLoop();
	void setLed(bool on);
	void postHome(const NotificationEntry &e);
	void changed();

	std::atomic<int> unread{0};
	std::atomic<uint32_t> gen{0};
	std::atomic<bool> foreground{true};
	std::atomic<bool> lidClosed{false};
	bool initialized = false;
};

} // namespace Core

#endif // CORE_NOTIFICATIONS_H
