#ifndef PROFILE_OVERLAY_H
#define PROFILE_OVERLAY_H

#include "discord/types.h"
#include <3ds.h>
#include <string>

namespace UI {

// Someone's profile on both screens: avatar, name, status and what they are doing (their activity: a game, music,
// a custom status), then bio and the friendship (add, accept, decline, cancel, remove). Opened from a message's
// menu. Activity is only known for friends (and whoever the gateway sends a presence for).
// "Online", "Idle"... and the one-line summary of what someone is doing ("Playing X", a custom status...), empty
// when nothing: also used by a DM's header.
std::string profileStatusText(const Discord::Presence &presence);
std::string profileActivityLine(const Discord::Presence &presence);

class ProfileOverlay {
  public:
	bool isOpen() const { return open; }
	void show(const Discord::User &user, const std::string &displayName);
	void close();

	void update(u32 kDown, u32 kHeld); // main thread
	void renderTop();
	void renderBottom();

  private:
	enum class Action { NONE, ADD, ACCEPT, DECLINE, CANCEL, REMOVE };
	struct Buttons {
		Action primary = Action::NONE;   // A
		Action secondary = Action::NONE; // Y
	};

	Buttons buttons() const;
	void run(Action action);
	std::string label(Action action) const;

	bool open = false;
	Discord::User user;
	std::string name;
	bool isSelf = false;
	bool busy = false;
	u64 removeAskedAt = 0; // Y once asks, Y again within 4 s removes a friend
};

} // namespace UI

#endif // PROFILE_OVERLAY_H
