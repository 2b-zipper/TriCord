#include "ui/profile_overlay.h"
#include "core/i18n.h"
#include "discord/avatar_cache.h"
#include "discord/discord_client.h"
#include "ui/markdown_renderer.h"
#include "ui/screen_manager.h"
#include "utils/message_utils.h"
#include "utils/redraw.h"
#include <algorithm>
#include <ctime>
#include <mutex>

namespace UI {

namespace {

// The answer of a friend request comes from a network thread: it waits here (not in the overlay, which may be
// gone by then) until update() shows it.
std::mutex g_resultMutex;
std::string g_pendingToast;
bool g_resultArrived = false;

constexpr float BTN_W = 140.0f;
constexpr float BTN_H = 26.0f;
constexpr float BTN_Y = 168.0f;
constexpr float BTN_A_X = 10.0f;
constexpr float BTN_Y_X = 170.0f;

// Cuts text so it fits in maxW, without splitting a UTF-8 sequence.
std::string fit(const std::string &text, float scale, float maxW) {
	if (measureText(text, scale, scale) <= maxW) {
		return text;
	}
	std::string s = text;
	while (!s.empty() && measureText(s + "...", scale, scale) > maxW) {
		s.pop_back();
		while (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0x80) {
			s.pop_back();
		}
		if (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0xC0) {
			s.pop_back();
		}
	}
	return s + "...";
}

std::string statusText(const Discord::Presence &p) {
	switch (p.status) {
	case Discord::UserStatus::ONLINE:
		return TR("profile.status.online");
	case Discord::UserStatus::IDLE:
		return TR("profile.status.idle");
	case Discord::UserStatus::DND:
		return TR("profile.status.dnd");
	case Discord::UserStatus::OFFLINE:
	case Discord::UserStatus::INVISIBLE:
		return TR("profile.status.offline");
	default:
		return TR("profile.status.unknown");
	}
}

u32 statusColor(const Discord::Presence &p) {
	switch (p.status) {
	case Discord::UserStatus::ONLINE:
		return ScreenManager::colorSuccess();
	case Discord::UserStatus::IDLE:
		return C2D_Color32(250, 168, 26, 255);
	case Discord::UserStatus::DND:
		return ScreenManager::colorError();
	default:
		return ScreenManager::colorTextMuted();
	}
}

// "2 h 15" / "12 min": how long since the activity started.
std::string elapsed(long long startedMs) {
	if (startedMs <= 0) {
		return "";
	}
	const long long nowMs = (long long)time(nullptr) * 1000LL;
	if (nowMs <= startedMs) {
		return "";
	}
	const long long minutes = (nowMs - startedMs) / 60000LL;
	char buf[32];
	if (minutes >= 60) {
		snprintf(buf, sizeof(buf), "%lld h %02lld", minutes / 60, minutes % 60);
	} else {
		snprintf(buf, sizeof(buf), "%lld min", minutes);
	}
	return Core::I18n::format(TR("activity.since"), buf);
}

// The first line of an activity: "Playing X", "Listening to Spotify"... or, for a custom status, its text.
std::string activityTitle(const Discord::Activity &a) {
	switch (a.type) {
	case 0:
		return Core::I18n::format(TR("activity.playing"), a.name);
	case 1:
		return Core::I18n::format(TR("activity.streaming"), a.details.empty() ? a.name : a.details);
	case 2:
		return Core::I18n::format(TR("activity.listening"), a.name);
	case 3:
		return Core::I18n::format(TR("activity.watching"), a.name);
	case 5:
		return Core::I18n::format(TR("activity.competing"), a.name);
	default:
		return a.state; // 4: custom status
	}
}

void drawButton(float x, const std::string &glyph, const std::string &text, bool enabled) {
	const u32 bg = enabled ? ScreenManager::colorAccent() : ScreenManager::colorBackgroundLight();
	drawRoundedRect(x, BTN_Y, 0.6f, BTN_W, BTN_H, 6.0f, bg);
	const std::string full = glyph + " " + text;
	drawText(x + (BTN_W - measureText(full, 0.4f, 0.4f)) / 2.0f, BTN_Y + 6.0f, 0.62f, 0.4f, 0.4f,
	         enabled ? ScreenManager::colorWhite() : ScreenManager::colorTextMuted(), full);
}

} // namespace

std::string profileStatusText(const Discord::Presence &presence) { return statusText(presence); }

std::string profileActivityLine(const Discord::Presence &presence) {
	for (const Discord::Activity &a : presence.activities) {
		std::string title = activityTitle(a);
		if (title.empty()) {
			continue;
		}
		// Music: the song after the title; a game: what it is doing.
		if (a.type == 2 && !a.details.empty()) {
			title += ": " + a.details;
		} else if (a.type != 4 && !a.details.empty() && a.type != 1) {
			title += " - " + a.details;
		}
		return title;
	}
	return "";
}

void ProfileOverlay::show(const Discord::User &u, const std::string &displayName) {
	user = u;
	name = displayName.empty() ? u.username : displayName;
	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	isSelf = u.id == client.getCurrentUser().id;
	busy = false;
	removeAskedAt = 0;
	{
		std::lock_guard<std::mutex> lock(g_resultMutex);
		g_pendingToast.clear();
		g_resultArrived = false;
	}
	client.fetchUserProfile(u.id); // bio and pronouns (once: the client keeps them)
	open = true;
	Utils::requestRedraw();
}

void ProfileOverlay::close() {
	open = false;
	Utils::requestRedraw();
}

ProfileOverlay::Buttons ProfileOverlay::buttons() const {
	Buttons b;
	if (isSelf || user.bot) {
		return b;
	}
	switch (Discord::DiscordClient::getInstance().getRelationship(user.id)) {
	case Discord::Relationship::NONE:
		b.primary = Action::ADD;
		break;
	case Discord::Relationship::INCOMING:
		b.primary = Action::ACCEPT;
		b.secondary = Action::DECLINE;
		break;
	case Discord::Relationship::OUTGOING:
		b.secondary = Action::CANCEL;
		break;
	case Discord::Relationship::FRIEND:
		b.secondary = Action::REMOVE;
		break;
	default:
		break; // blocked: nothing here
	}
	return b;
}

std::string ProfileOverlay::label(Action action) const {
	switch (action) {
	case Action::ADD:
		return TR("profile.add_friend");
	case Action::ACCEPT:
		return TR("profile.accept");
	case Action::DECLINE:
		return TR("profile.decline");
	case Action::CANCEL:
		return TR("profile.cancel_request");
	case Action::REMOVE:
		return removeAskedAt != 0 ? TR("profile.remove_confirm") : TR("profile.remove_friend");
	default:
		return "";
	}
}

void ProfileOverlay::run(Action action) {
	if (action == Action::NONE || busy) {
		return;
	}
	if (action == Action::REMOVE) {
		const u64 now = osGetTime();
		if (removeAskedAt == 0 || now - removeAskedAt > 4000) {
			removeAskedAt = now; // a second press confirms
			Utils::requestRedraw();
			return;
		}
		removeAskedAt = 0;
	}
	busy = true;
	auto done = [](bool ok, const std::string &message) {
		std::lock_guard<std::mutex> lock(g_resultMutex);
		g_pendingToast = ok ? TR("profile.friend_done") : Core::I18n::format(TR("profile.friend_failed"), message);
		g_resultArrived = true;
	};
	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	if (action == Action::ADD || action == Action::ACCEPT) {
		client.addFriend(user.id, done);
	} else {
		client.removeRelationship(user.id, done);
	}
}

void ProfileOverlay::update(u32 kDown, u32 kHeld) {
	(void)kHeld;
	{
		std::lock_guard<std::mutex> lock(g_resultMutex);
		if (g_resultArrived) {
			g_resultArrived = false;
			ScreenManager::getInstance().showToast(g_pendingToast);
			g_pendingToast.clear();
			busy = false;
			Utils::requestRedraw();
		}
	}
	if (removeAskedAt != 0 && osGetTime() - removeAskedAt > 4000) {
		removeAskedAt = 0;
		Utils::requestRedraw();
	}
	if (kDown) {
		Utils::requestRedraw();
	}
	if (kDown & KEY_B) {
		close();
		return;
	}
	const Buttons b = buttons();
	if ((kDown & KEY_A) && b.primary != Action::NONE) {
		run(b.primary);
	} else if ((kDown & KEY_Y) && b.secondary != Action::NONE) {
		run(b.secondary);
	}
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		if (t.py >= BTN_Y && t.py <= BTN_Y + BTN_H) {
			if (t.px >= BTN_A_X && t.px <= BTN_A_X + BTN_W && b.primary != Action::NONE) {
				run(b.primary);
			} else if (t.px >= BTN_Y_X && t.px <= BTN_Y_X + BTN_W && b.secondary != Action::NONE) {
				run(b.secondary);
			}
		} else if (t.py > 205) {
			close(); // the footer: back
		}
	}
}

void ProfileOverlay::renderTop() {
	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	const Discord::Presence presence = client.getPresence(user.id);
	const int relationship = client.getRelationship(user.id);

	C2D_DrawRectSolid(0, 0, 0.5f, 400, 240, ScreenManager::colorBackgroundDark());

	// identity
	const float av = 64.0f;
	C3D_Tex *avatar = Discord::AvatarCache::getInstance().getAvatar(user.id, user.avatar, user.discriminator);
	if (avatar) {
		Tex3DS_SubTexture sub = {(u16)avatar->width, (u16)avatar->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image img = {avatar, &sub};
		C2D_DrawImageAt(img, 14.0f, 14.0f, 0.55f, nullptr, av / avatar->width, av / avatar->height);
	} else {
		drawRoundedRect(14.0f, 14.0f, 0.55f, av, av, 8.0f, ScreenManager::colorBackgroundLight());
	}
	drawText(90.0f, 16.0f, 0.6f, 0.6f, 0.6f, ScreenManager::colorText(), fit(name, 0.6f, 300.0f));
	std::string handle = "@" + user.username;
	drawText(90.0f, 38.0f, 0.6f, 0.42f, 0.42f, ScreenManager::colorTextMuted(), fit(handle, 0.42f, 250.0f));
	if (user.bot) {
		drawText(90.0f + measureText(handle, 0.42f, 0.42f) + 6.0f, 39.0f, 0.6f, 0.35f, 0.35f,
		         ScreenManager::colorSelection(), TR("profile.bot"));
	}
	drawCircle(97.0f, 61.0f, 0.6f, 5.0f, statusColor(presence));
	drawText(108.0f, 54.0f, 0.6f, 0.42f, 0.42f, ScreenManager::colorText(), statusText(presence));
	if (relationship == Discord::Relationship::FRIEND) {
		drawText(250.0f, 54.0f, 0.6f, 0.38f, 0.38f, ScreenManager::colorSuccess(), TR("profile.is_friend"));
	} else if (relationship == Discord::Relationship::OUTGOING) {
		drawText(250.0f, 54.0f, 0.6f, 0.36f, 0.36f, ScreenManager::colorTextMuted(), TR("profile.request_sent"));
	} else if (relationship == Discord::Relationship::INCOMING) {
		drawText(250.0f, 54.0f, 0.6f, 0.36f, 0.36f, ScreenManager::colorAccent(), TR("profile.request_received"));
	} else if (relationship == Discord::Relationship::BLOCKED) {
		drawText(250.0f, 54.0f, 0.6f, 0.38f, 0.38f, ScreenManager::colorError(), TR("profile.blocked"));
	}

	// activity
	C2D_DrawRectSolid(14.0f, 90.0f, 0.55f, 372.0f, 1.0f, ScreenManager::colorBackgroundLight());
	drawText(14.0f, 96.0f, 0.6f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), TR("profile.activity"));
	float y = 114.0f;
	int shown = 0;
	for (const Discord::Activity &a : presence.activities) {
		const std::string title = activityTitle(a);
		if (title.empty() || y > 200.0f) {
			continue;
		}
		shown++;
		drawText(14.0f, y, 0.6f, 0.46f, 0.46f, ScreenManager::colorText(), fit(title, 0.46f, 372.0f));
		y += 17.0f;
		if (a.type != 4 && !a.details.empty() && a.type != 1) {
			drawText(14.0f, y, 0.6f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), fit(a.details, 0.4f, 372.0f));
			y += 14.0f;
		}
		if (a.type != 4 && !a.state.empty()) {
			drawText(14.0f, y, 0.6f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), fit(a.state, 0.4f, 372.0f));
			y += 14.0f;
		}
		const std::string since = (a.type == 0 || a.type == 1) ? elapsed(a.startedAt) : "";
		if (!since.empty()) {
			drawText(14.0f, y, 0.6f, 0.36f, 0.36f, ScreenManager::colorTextMuted(), since);
			y += 13.0f;
		}
		y += 6.0f;
	}
	if (shown == 0) {
		const bool hidden = !presence.known && relationship != Discord::Relationship::FRIEND && !isSelf;
		drawText(14.0f, y, 0.6f, 0.4f, 0.4f, ScreenManager::colorTextMuted(),
		         hidden ? TR("profile.activity_hidden") : TR("profile.no_activity"));
	}
}

void ProfileOverlay::renderBottom() {
	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, ScreenManager::colorBackgroundDark());

	// about: pronouns, bio, account age
	const Discord::UserProfile profile = client.getUserProfile(user.id);
	float y = 10.0f;
	drawText(10.0f, y, 0.6f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), TR("profile.bio"));
	y += 16.0f;
	if (!profile.pronouns.empty()) {
		drawText(10.0f, y, 0.6f, 0.38f, 0.38f, ScreenManager::colorTextMuted(), fit(profile.pronouns, 0.38f, 300.0f));
		y += 15.0f;
	}
	if (!profile.bio.empty()) {
		auto bio = UI::MarkdownRenderer::get(profile.bio, 300.0f, 0.4f, 13.0f / 0.4f);
		UI::MarkdownRenderer::draw(*bio, 10.0f, y, 0.6f, ScreenManager::colorText(), 5);
		y += std::min(UI::MarkdownRenderer::heightOf(*bio, 5), 70.0f) + 4.0f;
	}
	const time_t created = MessageUtils::snowflakeToTimestamp(user.id);
	if (created > 0) {
		drawText(10.0f, std::max(y, 120.0f), 0.6f, 0.35f, 0.35f, ScreenManager::colorTextMuted(),
		         Core::I18n::format(TR("profile.member_since"),
		                            MessageUtils::getLocalDateString(MessageUtils::getISOTimestamp(created))));
	}

	// the friendship
	const Buttons b = buttons();
	if (b.primary != Action::NONE) {
		drawButton(BTN_A_X, "", label(b.primary), !busy);
	}
	if (b.secondary != Action::NONE) {
		drawButton(BTN_Y_X, "", label(b.secondary), !busy);
	}
	drawText(10.0f, 214.0f, 0.65f, 0.38f, 0.38f, ScreenManager::colorTextMuted(), " " + TR("profile.close"));
}

} // namespace UI
