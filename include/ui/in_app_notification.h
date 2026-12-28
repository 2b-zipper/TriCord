#ifndef IN_APP_NOTIFICATION_H
#define IN_APP_NOTIFICATION_H

#include <3ds.h>
#include <deque>
#include <mutex>
#include <string>

namespace UI {

struct InAppNotificationItem {
	std::string channelId;
	std::string guildId;
	std::string authorId;
	std::string authorAvatar;
	std::string authorDiscriminator;
	std::string authorName;
	std::string contextLabel;
	std::string previewText;
	bool isMention = false;
	bool isDm = false;
};

class InAppNotification {
  public:
	void enqueue(const InAppNotificationItem &item);
	void update();
	bool handleTouch(u32 kDown);
	void dismiss();
	void dismissForChannel(const std::string &channelId);
	void clear();

	bool isVisible() const { return state != State::HIDDEN; }
	bool isAnimating() const { return state != State::HIDDEN; }

	void renderTop();
	void renderBottom();

  private:
	enum class State { HIDDEN, SLIDING_IN, HOLDING, SLIDING_OUT };

	static constexpr size_t MAX_QUEUE = 4;
	static constexpr int SLIDE_IN_FRAMES = 14;
	static constexpr int HOLD_FRAMES = 240;
	static constexpr int HOLD_QUEUED_FRAMES = 60;
	static constexpr int SLIDE_OUT_FRAMES = 12;

	bool isItemSuppressed(const InAppNotificationItem &item) const;
	bool hasValidQueuedItemLocked() const;
	void startNextLocked();

	mutable std::mutex queueMutex;
	std::deque<InAppNotificationItem> pendingQueue;

	InAppNotificationItem active;
	State state = State::HIDDEN;
	int stateFrame = 0;
	float slideProgress = 0.0f;
	float slideOutStart = 1.0f;
};

} // namespace UI

#endif // IN_APP_NOTIFICATION_H
