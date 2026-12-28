#include "ui/notifications_screen.h"
#include "core/i18n.h"
#include "core/notifier_service.h"
#include "discord/avatar_cache.h"
#include "discord/discord_client.h"
#include "ui/screen_manager.h"
#include "utils/redraw.h"
#include "utils/utf8_utils.h"
#include <algorithm>
#include <cmath>
#include <ctime>

namespace UI {

namespace {

constexpr float ROW_H = 50.0f;
constexpr float LIST_TOP = 30.0f;
constexpr float LIST_H = 240.0f - LIST_TOP;

std::string ago(time_t t) {
	const long d = (long)(time(nullptr) - t);
	if (d < 60) {
		return "<1" + TR("time.minutes_ago");
	}
	if (d < 3600) {
		return std::to_string(d / 60) + TR("time.minutes_ago");
	}
	if (d < 86400) {
		return std::to_string(d / 3600) + TR("time.hours_ago");
	}
	return std::to_string(d / 86400) + TR("time.days_ago");
}

void drawAvatar(const Core::NotificationEntry &e, float x, float y, float size) {
	C3D_Tex *tex = e.authorId.empty()
	                   ? nullptr
	                   : Discord::AvatarCache::getInstance().getAvatar(e.authorId, e.authorAvatar, e.authorDiscriminator);
	if (tex) {
		Tex3DS_SubTexture sub = {(u16)tex->width, (u16)tex->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image img = {tex, &sub};
		C2D_DrawImageAt(img, x, y, 0.55f, nullptr, size / tex->width, size / tex->height);
	} else {
		drawRoundedRect(x, y, 0.55f, size, size, size / 2.0f, ScreenManager::colorBackgroundLight());
		const std::string initial = e.author.empty() ? "?" : Utils::Utf8::getFirstChar(e.author);
		drawText(x + (size - measureText(initial, 0.5f, 0.5f)) / 2, y + 8, 0.56f, 0.5f, 0.5f, ScreenManager::colorText(),
		         initial);
	}
}

} // namespace

void NotificationsScreen::onEnter() {
	refresh();
	selected = 0;
	scroll = targetScroll = 0.0f;
}

void NotificationsScreen::refresh() {
	auto &center = Core::Notifications::getInstance();
	if (center.generation() == seenGeneration) {
		return;
	}
	seenGeneration = center.generation();
	items = center.entries();
	selected = std::clamp(selected, 0, std::max(0, (int)items.size() - 1));
}

void NotificationsScreen::keepVisible() {
	const float top = selected * ROW_H;
	if (top < targetScroll) {
		targetScroll = top;
	} else if (top + ROW_H > targetScroll + LIST_H) {
		targetScroll = top + ROW_H - LIST_H;
	}
	targetScroll = std::max(0.0f, targetScroll);
}

void NotificationsScreen::open(int index) {
	if (index < 0 || index >= (int)items.size()) {
		return;
	}
	const Core::NotificationEntry e = items[index];
	Core::Notifications::getInstance().markChannelRead(e.channelId);
	auto &sm = ScreenManager::getInstance();
	sm.setSelectedGuildId(e.guildId);
	Discord::DiscordClient::getInstance().setSelectedGuildId(e.guildId);
	Discord::DiscordClient::getInstance().setSelectedChannelId(e.channelId);
	sm.pushScreen(ScreenType::MESSAGES);
}

void NotificationsScreen::update() {
	refresh();
	const u32 kDown = hidKeysDown();
	const u32 kHeld = hidKeysHeld();
	const int count = (int)items.size();

	if (kDown & KEY_B) {
		ScreenManager::getInstance().returnToPreviousScreen();
		return;
	}
	if (kDown & KEY_X) {
		Core::Notifications::getInstance().markAllRead();
		ScreenManager::getInstance().showToast(TR("notify.all_read"));
	}
	if (kDown & KEY_Y) {
		Core::Notifications::getInstance().clear();
		ScreenManager::getInstance().showToast(TR("notify.cleared"));
	}
	if (count > 0) {
		int step = 0;
		if (kDown & KEY_DOWN) {
			step = 1;
			repeat = 0;
		} else if (kDown & KEY_UP) {
			step = -1;
			repeat = 0;
		} else if (kHeld & (KEY_DOWN | KEY_UP)) {
			if (++repeat > 20 && repeat % 5 == 0) {
				step = (kHeld & KEY_DOWN) ? 1 : -1;
			}
		}
		if (kDown & KEY_RIGHT) {
			step = 4;
		} else if (kDown & KEY_LEFT) {
			step = -4;
		}
		if (step) {
			selected = std::clamp(selected + step, 0, count - 1);
			keepVisible();
		}
		if (kDown & KEY_A) {
			open(selected);
			return;
		}
	}
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		if (t.py >= 196 && t.py <= 226) {
			if (t.px >= 10 && t.px < 105) {
				open(selected);
				return;
			} else if (t.px >= 112 && t.px < 208) {
				Core::Notifications::getInstance().markAllRead();
			} else if (t.px >= 215 && t.px <= 310) {
				Core::Notifications::getInstance().clear();
			}
		}
	}
	scroll += (targetScroll - scroll) * 0.35f;
	if (std::fabs(targetScroll - scroll) < 0.5f) {
		scroll = targetScroll;
	}
}

void NotificationsScreen::renderTop(C3D_RenderTarget *target) {
	C2D_TargetClear(target, ScreenManager::colorBackground());
	C2D_SceneBegin(target);

	const int unread = Core::Notifications::getInstance().unreadCount();
	for (int i = std::max(0, (int)(scroll / ROW_H)); i < (int)items.size(); i++) {
		const float y = LIST_TOP + i * ROW_H - scroll;
		if (y > 240) {
			break;
		}
		const Core::NotificationEntry &e = items[i];
		const bool sel = i == selected;
		if (sel) {
			drawRoundedRect(6, y + 2, 0.5f, 388, ROW_H - 4, 8.0f, ScreenManager::colorSelection());
		}
		const u32 ink = sel ? ScreenManager::colorWhite() : ScreenManager::colorText();
		const u32 muted = sel ? ScreenManager::colorWhite() : ScreenManager::colorTextMuted();
		if (!e.read) {
			drawCircle(14, y + ROW_H / 2, 0.56f, 4, C2D_Color32(0x58, 0x65, 0xF2, 0xFF));
		}
		drawAvatar(e, 24, y + 9, 32);
		const std::string when = ago(e.time);
		const float whenW = measureText(when, 0.38f, 0.38f);
		drawText(388 - whenW, y + 7, 0.57f, 0.38f, 0.38f, muted, when);
		std::string head = e.author;
		if (e.mention) {
			head += "  @";
		}
		drawRichText(64, y + 5, 0.57f, 0.46f, 0.46f, ink, getTruncatedRichText(head, 300 - whenW, 0.46f, 0.46f));
		const std::string where = e.direct ? (e.where.empty() ? TR("notify.direct") : e.where) : e.where;
		drawText(64, y + 20, 0.57f, 0.36f, 0.36f, muted, getTruncatedText(where, 320, 0.36f, 0.36f));
		drawRichText(64, y + 32, 0.57f, 0.4f, 0.4f, ink, getTruncatedRichText(e.text, 322, 0.4f, 0.4f));
	}
	if (items.empty()) {
		drawCenteredText(110.0f, 0.6f, 0.55f, 0.55f, ScreenManager::colorTextMuted(), TR("notify.empty"), 400.0f);
	}

	// header over the list
	C2D_DrawRectSolid(0, 0, 0.7f, 400, LIST_TOP - 2, ScreenManager::colorBackgroundDark());
	std::string title = TR("notify.title");
	if (unread > 0) {
		title += " (" + std::to_string(unread) + ")";
	}
	drawText(46.0f, 6.0f, 0.75f, 0.55f, 0.55f, ScreenManager::colorText(), title);
	C2D_DrawRectSolid(0, LIST_TOP - 2, 0.72f, 400, 1, ScreenManager::colorSeparator());
	drawScrollbar(std::max(0.0f, items.size() * ROW_H - LIST_H), scroll, LIST_TOP, LIST_H);
}

void NotificationsScreen::renderBottom(C3D_RenderTarget *target) {
	C2D_TargetClear(target, ScreenManager::colorBackgroundDark());
	C2D_SceneBegin(target);
	C2D_DrawRectSolid(0, 0, 0.0f, 320, 240, ScreenManager::colorBackgroundDark());

	if (selected >= 0 && selected < (int)items.size()) {
		const Core::NotificationEntry &e = items[selected];
		drawAvatar(e, 46, 10, 32);
		drawRichText(86, 10, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(),
		             getTruncatedRichText(e.author, 224, 0.5f, 0.5f));
		const std::string where = e.direct ? TR("notify.direct") : e.where;
		drawText(86, 28, 0.6f, 0.38f, 0.38f, ScreenManager::colorTextMuted(), getTruncatedText(where, 224, 0.38f, 0.38f));
		// the message, wrapped on up to 8 lines
		std::string rest = e.text;
		float y = 52;
		for (int line = 0; line < 7 && !rest.empty(); line++) {
			std::string part = getTruncatedRichText(rest, 296, 0.42f, 0.42f);
			// getTruncatedRichText adds "..." when it cuts: keep the cut text for the next line
			std::string shown = part;
			if (part.size() >= 3 && part.compare(part.size() - 3, 3, "...") == 0 && part.size() - 3 < rest.size()) {
				shown = part.substr(0, part.size() - 3);
				size_t space = shown.find_last_of(' ');
				if (space != std::string::npos && space > shown.size() / 2) {
					shown = shown.substr(0, space);
				}
			}
			if (shown.empty()) {
				shown = part;
			}
			drawRichText(12, y, 0.6f, 0.42f, 0.42f, ScreenManager::colorText(), shown);
			rest = shown.size() < rest.size() ? rest.substr(shown.size()) : "";
			if (!rest.empty() && rest[0] == ' ') {
				rest.erase(0, 1);
			}
			y += 16;
		}
	} else {
		drawCenteredText(90.0f, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(), Core::I18n::format(TR("notify.help"), Core::NotifierService::currentHotkeyName()), 320.0f);
	}

	const std::string labels[3] = {" " + TR("common.open"), " " + TR("notify.mark_read"),
	                               " " + TR("notify.clear")};
	for (int i = 0; i < 3; i++) {
		const float x = 10 + i * 103.0f;
		drawRoundedRect(x, 196, 0.6f, 95, 30, 8.0f,
		                i == 0 ? ScreenManager::colorAccent() : ScreenManager::colorBackgroundLight());
		const float w = measureText(labels[i], 0.42f, 0.42f);
		drawText(x + (95 - w) / 2, 204, 0.65f, 0.42f, 0.42f,
		         i == 0 ? ScreenManager::colorWhite() : ScreenManager::colorText(), labels[i]);
	}
	drawText(10, 228, 0.65f, 0.34f, 0.34f, ScreenManager::colorTextMuted(), " " + TR("common.back"));

	// The background notifier (Luma module): is it watching while TriCord is closed?
	// Read from the SD card at most every 2 s, not every frame.
	static std::string state;
	static u64 stateAt = 0;
	if (state.empty() || osGetTime() - stateAt > 2000) {
		state = Core::NotifierService::getInstance().statusText();
		stateAt = osGetTime();
	}
	const size_t cut = state.find(" - ");
	const std::string first = cut == std::string::npos ? state : state.substr(0, cut);
	const std::string second = cut == std::string::npos ? "" : state.substr(cut + 3);
	drawText(10, second.empty() ? 182 : 170, 0.65f, 0.34f, 0.34f, ScreenManager::colorTextMuted(),
	         getTruncatedText(first, 300, 0.34f, 0.34f));
	if (!second.empty()) {
		drawText(10, 182, 0.65f, 0.34f, 0.34f, ScreenManager::colorTextMuted(), getTruncatedText(second, 300, 0.34f, 0.34f));
	}
}

} // namespace UI
