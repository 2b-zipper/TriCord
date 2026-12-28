#ifndef NOTIFICATIONS_SCREEN_H
#define NOTIFICATIONS_SCREEN_H

#include "core/notifications.h"
#include "screen_manager.h"
#include <vector>

namespace UI {

// Hamburger menu > Notifications: only the notifications (mentions, DMs, followed channels), newest first.
// A opens the conversation, X marks everything read, Y clears the list.
class NotificationsScreen : public Screen {
  public:
	NotificationsScreen() = default;
	~NotificationsScreen() override = default;

	void update() override;
	void renderTop(C3D_RenderTarget *target) override;
	void renderBottom(C3D_RenderTarget *target) override;
	void onEnter() override;
	bool isAnimating() const override { return scroll != targetScroll; }

  private:
	std::vector<Core::NotificationEntry> items;
	uint32_t seenGeneration = (uint32_t)-1;
	int selected = 0;
	float scroll = 0.0f;
	float targetScroll = 0.0f;
	int repeat = 0;

	void refresh();
	void open(int index);
	void keepVisible();
};

} // namespace UI

#endif // NOTIFICATIONS_SCREEN_H
