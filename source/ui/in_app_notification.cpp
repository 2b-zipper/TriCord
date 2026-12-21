#include "ui/in_app_notification.h"
#include "core/config.h"
#include "core/i18n.h"
#include "discord/avatar_cache.h"
#include "discord/discord_client.h"
#include "ui/screen_manager.h"
#include "utils/redraw.h"
#include "utils/utf8_utils.h"
#include <algorithm>
#include <citro2d.h>

namespace UI {

namespace {

constexpr float CARD_X = 12.0f;
constexpr float CARD_W = 376.0f;
constexpr float CARD_H = 48.0f;
constexpr float CARD_R = 12.0f;
constexpr float CARD_TARGET_Y = 8.0f;
constexpr float AVATAR_SIZE = 30.0f;

constexpr float PILL_X = 34.0f;
constexpr float PILL_W = 278.0f;
constexpr float PILL_H = 26.0f;
constexpr float PILL_R = 8.0f;
constexpr float PILL_TARGET_Y = 3.0f;
constexpr float PILL_CLOSE_W = 28.0f;

u32 withAlpha(u32 color, u8 alpha) { return (color & 0x00FFFFFFu) | (static_cast<u32>(alpha) << 24); }

u32 blendOpaque(u32 base, u32 top, float alpha) {
	alpha = std::clamp(alpha, 0.0f, 1.0f);
	auto mix = [alpha](u8 c1, u8 c2) -> u8 { return static_cast<u8>(c1 + (c2 - c1) * alpha + 0.5f); };
	u8 r = mix((base >> 0) & 0xFF, (top >> 0) & 0xFF);
	u8 g = mix((base >> 8) & 0xFF, (top >> 8) & 0xFF);
	u8 b = mix((base >> 16) & 0xFF, (top >> 16) & 0xFF);
	return C2D_Color32(r, g, b, 255);
}

float easeOutCubic(float t) {
	float u = 1.0f - std::clamp(t, 0.0f, 1.0f);
	return 1.0f - u * u * u;
}

float easeInCubic(float t) {
	float c = std::clamp(t, 0.0f, 1.0f);
	return c * c * c;
}

} // namespace

void InAppNotification::enqueue(const InAppNotificationItem &item) {
	// Only lock queueMutex here: callers hold DiscordClient::clientMutex.
	{
		std::lock_guard<std::mutex> lock(queueMutex);
		if (pendingQueue.size() >= MAX_QUEUE) {
			pendingQueue.pop_front();
		}
		pendingQueue.push_back(item);
	}
	Utils::requestRedraw();
}

bool InAppNotification::isItemSuppressed(const InAppNotificationItem &item) const {
	ScreenType type = ScreenManager::getInstance().getCurrentType();
	if (type == ScreenType::LOGIN || type == ScreenType::DISCLAIMER || type == ScreenType::ADD_ACCOUNT) {
		return true;
	}
	if (type == ScreenType::MESSAGES && Discord::DiscordClient::getInstance().getSelectedChannelId() == item.channelId) {
		return true;
	}
	return false;
}

bool InAppNotification::hasValidQueuedItemLocked() const {
	for (const auto &it : pendingQueue) {
		if (!isItemSuppressed(it)) {
			return true;
		}
	}
	return false;
}

void InAppNotification::startNextLocked() {
	while (!pendingQueue.empty()) {
		InAppNotificationItem next = std::move(pendingQueue.front());
		pendingQueue.pop_front();
		if (isItemSuppressed(next)) {
			continue;
		}
		active = std::move(next);
		state = State::SLIDING_IN;
		stateFrame = 0;
		slideProgress = 0.0f;
		Discord::AvatarCache::getInstance().prefetchAvatar(active.authorId, active.authorAvatar,
		                                                   active.authorDiscriminator);
		Utils::requestRedraw();
		return;
	}
	state = State::HIDDEN;
	stateFrame = 0;
	slideProgress = 0.0f;
}

void InAppNotification::update() {
	std::lock_guard<std::mutex> lock(queueMutex);

	if (state == State::HIDDEN) {
		if (!pendingQueue.empty()) {
			startNextLocked();
		}
		return;
	}

	if (isItemSuppressed(active) && state != State::SLIDING_OUT) {
		state = State::SLIDING_OUT;
		stateFrame = 0;
		slideOutStart = slideProgress;
	}

	stateFrame++;
	switch (state) {
	case State::SLIDING_IN: {
		float t = (float)stateFrame / (float)SLIDE_IN_FRAMES;
		slideProgress = easeOutCubic(t);
		if (stateFrame >= SLIDE_IN_FRAMES) {
			slideProgress = 1.0f;
			state = State::HOLDING;
			stateFrame = 0;
		}
		break;
	}
	case State::HOLDING: {
		slideProgress = 1.0f;
		int limit = hasValidQueuedItemLocked() ? HOLD_QUEUED_FRAMES : HOLD_FRAMES;
		if (stateFrame >= limit) {
			state = State::SLIDING_OUT;
			stateFrame = 0;
			slideOutStart = 1.0f;
		}
		break;
	}
	case State::SLIDING_OUT: {
		float t = (float)stateFrame / (float)SLIDE_OUT_FRAMES;
		slideProgress = slideOutStart * (1.0f - easeInCubic(t));
		if (stateFrame >= SLIDE_OUT_FRAMES) {
			slideProgress = 0.0f;
			startNextLocked();
		}
		break;
	}
	case State::HIDDEN:
		break;
	}
}

bool InAppNotification::handleTouch(u32 kDown) {
	if ((state != State::SLIDING_IN && state != State::HOLDING) || !(kDown & KEY_TOUCH)) {
		return false;
	}

	float pillY = (-PILL_H - 4.0f) + (PILL_TARGET_Y + PILL_H + 4.0f) * slideProgress;
	touchPosition touch;
	hidTouchRead(&touch);
	if (touch.px < PILL_X || touch.px > PILL_X + PILL_W || touch.py < pillY || touch.py > pillY + PILL_H) {
		return false;
	}

	if (touch.px >= PILL_X + PILL_W - PILL_CLOSE_W) {
		dismiss();
		return true;
	}

	std::string targetChannelId;
	std::string targetGuildId;
	{
		std::lock_guard<std::mutex> lock(queueMutex);
		targetChannelId = active.channelId;
		targetGuildId = active.isDm ? "DM" : active.guildId;
		state = State::HIDDEN;
		stateFrame = 0;
		slideProgress = 0.0f;
		pendingQueue.erase(
		    std::remove_if(pendingQueue.begin(), pendingQueue.end(),
		                   [&targetChannelId](const InAppNotificationItem &it) { return it.channelId == targetChannelId; }),
		    pendingQueue.end());
	}

	if (!targetChannelId.empty()) {
		auto &client = Discord::DiscordClient::getInstance();
		client.setSelectedGuildId(targetGuildId);
		client.setSelectedChannelId(targetChannelId);
		auto &sm = ScreenManager::getInstance();
		sm.setSelectedGuildId(targetGuildId);
		sm.setScreen(ScreenType::MESSAGES);
	}
	Utils::requestRedraw();
	return true;
}

void InAppNotification::dismiss() {
	std::lock_guard<std::mutex> lock(queueMutex);
	if (state == State::SLIDING_IN || state == State::HOLDING) {
		state = State::SLIDING_OUT;
		stateFrame = 0;
		slideOutStart = slideProgress;
		Utils::requestRedraw();
	}
}

void InAppNotification::dismissForChannel(const std::string &channelId) {
	if (channelId.empty()) {
		return;
	}
	std::lock_guard<std::mutex> lock(queueMutex);
	pendingQueue.erase(
	    std::remove_if(pendingQueue.begin(), pendingQueue.end(),
	                   [&channelId](const InAppNotificationItem &it) { return it.channelId == channelId; }),
	    pendingQueue.end());
	if ((state == State::SLIDING_IN || state == State::HOLDING) && active.channelId == channelId) {
		state = State::SLIDING_OUT;
		stateFrame = 0;
		slideOutStart = slideProgress;
		Utils::requestRedraw();
	}
}

void InAppNotification::clear() {
	std::lock_guard<std::mutex> lock(queueMutex);
	pendingQueue.clear();
	state = State::HIDDEN;
	stateFrame = 0;
	slideProgress = 0.0f;
}

void InAppNotification::renderTop() {
	if (state == State::HIDDEN || slideProgress <= 0.001f) {
		return;
	}

	float y = (-CARD_H - 4.0f) + (CARD_TARGET_Y + CARD_H + 4.0f) * slideProgress;
	float fade = std::clamp(slideProgress * 1.35f, 0.0f, 1.0f);
	const float zBorder = 0.993f;
	const float zCard = 0.994f;
	const float zText = 0.995f;

	u32 borderColor = withAlpha(ScreenManager::colorSeparator(), (u8)(70.0f * fade));
	drawRoundedRect(CARD_X, y, zBorder, CARD_W, CARD_H, CARD_R, borderColor);
	drawRoundedRect(CARD_X + 1.0f, y + 1.0f, zCard, CARD_W - 2.0f, CARD_H - 2.0f, CARD_R - 1.0f,
	                withAlpha(ScreenManager::colorBackgroundDark(), (u8)(248.0f * fade)));

	float avatarX = CARD_X + 11.0f;
	float avatarY = y + 9.0f;
	C3D_Tex *avatarTex = nullptr;
	if (Config::getInstance().isShowAvatarsEnabled() && slideProgress > 0.05f) {
		avatarTex = Discord::AvatarCache::getInstance().getAvatar(active.authorId, active.authorAvatar,
		                                                          active.authorDiscriminator);
	}
	if (avatarTex) {
		Tex3DS_SubTexture subtex = {(u16)avatarTex->width, (u16)avatarTex->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image img = {avatarTex, &subtex};
		C2D_DrawImageAt(img, avatarX, avatarY, zText, nullptr, AVATAR_SIZE / avatarTex->width,
		                AVATAR_SIZE / avatarTex->height);
	} else {
		drawCircle(avatarX + AVATAR_SIZE * 0.5f, avatarY + AVATAR_SIZE * 0.5f, zText, AVATAR_SIZE * 0.5f,
		           withAlpha(ScreenManager::colorBackgroundLight(), (u8)(255.0f * fade)));
		std::string fallbackName = active.authorName.empty() ? "?" : active.authorName;
		std::string initial = Utils::Utf8::getFirstChar(fallbackName);
		float iw = measureText(initial, 0.48f, 0.48f);
		drawText(avatarX + (AVATAR_SIZE - iw) * 0.5f, avatarY + 7.5f, zText + 0.001f, 0.48f, 0.48f,
		         withAlpha(ScreenManager::colorText(), (u8)(255.0f * fade)), initial);
	}

	if (active.isMention) {
		float badgeX = avatarX + AVATAR_SIZE - 3.0f;
		float badgeY = avatarY + AVATAR_SIZE - 3.0f;
		drawCircle(badgeX, badgeY, zText + 0.0015f, 4.5f,
		           withAlpha(ScreenManager::colorBackgroundDark(), (u8)(255.0f * fade)));
		drawCircle(badgeX, badgeY, zText + 0.002f, 3.2f, withAlpha(ScreenManager::colorError(), (u8)(255.0f * fade)));
	}

	float textX = avatarX + AVATAR_SIZE + 10.0f;
	float textMaxW = (CARD_X + CARD_W - 12.0f) - textX;

	float authorMaxW = active.contextLabel.empty() ? textMaxW : 160.0f;
	std::string authorText = getTruncatedRichText(active.authorName, authorMaxW, 0.47f, 0.47f);
	drawRichText(textX, y + 8.0f, zText, 0.47f, 0.47f, withAlpha(ScreenManager::colorText(), (u8)(255.0f * fade)),
	             authorText);

	if (!active.contextLabel.empty()) {
		float authorW = measureRichText(authorText, 0.47f, 0.47f);
		float contextMaxW = textMaxW - authorW - 6.0f;
		if (contextMaxW > 28.0f) {
			std::string ctxText = getTruncatedRichText(active.contextLabel, contextMaxW, 0.38f, 0.38f);
			drawRichText(textX + authorW + 6.0f, y + 10.0f, zText, 0.38f, 0.38f,
			             withAlpha(ScreenManager::colorTextMuted(), (u8)(225.0f * fade)), ctxText);
		}
	}

	u32 previewColor =
	    withAlpha(blendOpaque(ScreenManager::colorText(), ScreenManager::colorTextMuted(), 0.25f), (u8)(255.0f * fade));
	std::string previewText = getTruncatedRichText(active.previewText, textMaxW, 0.43f, 0.43f);
	drawRichText(textX, y + 25.0f, zText, 0.43f, 0.43f, previewColor, previewText);
}

void InAppNotification::renderBottom() {
	if (state == State::HIDDEN || slideProgress <= 0.001f) {
		return;
	}

	float pillY = (-PILL_H - 4.0f) + (PILL_TARGET_Y + PILL_H + 4.0f) * slideProgress;
	float fade = std::clamp(slideProgress * 1.35f, 0.0f, 1.0f);
	const float zBorder = 0.953f;
	const float zBody = 0.954f;
	const float zText = 0.956f;

	u32 borderColor = withAlpha(ScreenManager::colorSeparator(), (u8)(70.0f * fade));
	drawRoundedRect(PILL_X, pillY, zBorder, PILL_W, PILL_H, PILL_R, borderColor);
	drawRoundedRect(PILL_X + 1.0f, pillY + 1.0f, zBody, PILL_W - 2.0f, PILL_H - 2.0f, PILL_R - 1.0f,
	                withAlpha(ScreenManager::colorBackgroundDark(), (u8)(250.0f * fade)));

	std::string openLabel = TR("notify.open");
	std::string targetHint = active.isDm ? active.authorName : active.contextLabel;
	float contentX = PILL_X + 12.0f;
	float contentMaxW = (PILL_X + PILL_W - PILL_CLOSE_W - 4.0f) - contentX;
	float openW = measureRichText(openLabel, 0.42f, 0.42f);
	drawRichText(contentX, pillY + 6.5f, zText, 0.42f, 0.42f,
	             withAlpha(ScreenManager::colorText(), (u8)(255.0f * fade)), openLabel);
	if (!targetHint.empty()) {
		float hintMaxW = contentMaxW - openW - 6.0f;
		if (hintMaxW > 18.0f) {
			std::string hintText = getTruncatedRichText(targetHint, hintMaxW, 0.40f, 0.40f);
			drawRichText(contentX + openW + 6.0f, pillY + 7.0f, zText, 0.40f, 0.40f,
			             withAlpha(ScreenManager::colorTextMuted(), (u8)(235.0f * fade)), hintText);
		}
	}

	float dividerX = PILL_X + PILL_W - PILL_CLOSE_W;
	C2D_DrawRectSolid(dividerX, pillY + 6.0f, zText, 1.0f, 14.0f,
	                  withAlpha(ScreenManager::colorSeparator(), (u8)(80.0f * fade)));

	float cx = dividerX + PILL_CLOSE_W * 0.5f;
	float cy = pillY + PILL_H * 0.5f;
	float half = 3.5f;
	u32 closeColor = withAlpha(ScreenManager::colorTextMuted(), (u8)(235.0f * fade));
	C2D_DrawLine(cx - half, cy - half, closeColor, cx + half, cy + half, closeColor, 1.5f, zText);
	C2D_DrawLine(cx + half, cy - half, closeColor, cx - half, cy + half, closeColor, 1.5f, zText);
}

} // namespace UI
