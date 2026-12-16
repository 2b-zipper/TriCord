#include "ui/forum_screen.h"
#include "core/config.h"
#include "core/i18n.h"
#include "discord/discord_client.h"
#include "log.h"
#include "ui/image_manager.h"
#include "ui/markdown_renderer.h"
#include "ui/screen_manager.h"
#include "utils/message_utils.h"
#include "utils/redraw.h"
#include <algorithm>

namespace UI {

namespace {

constexpr float LIST_TOP_PAD = 8.0f;
constexpr float LIST_BOTTOM_PAD = 10.0f;
constexpr float ARCHIVE_HEADER_H = 22.0f;
constexpr float CARD_RADIUS = 8.0f;

u32 forumWithAlpha(u32 color, u8 alpha) { return (color & 0x00FFFFFFu) | (static_cast<u32>(alpha) << 24); }

} // namespace

ForumScreen::ForumScreen(const std::string &channelId, const std::string &channelName)
    : channelId(channelId), channelName(channelName), guildId(""), activeThreadCount(0), repeatTimer(0), lastKey(0),
      isLoading(true), aliveToken(std::make_shared<bool>(true)) {
	auto &sm = ScreenManager::getInstance();
	selectedIndex = sm.getLastForumIndex(channelId);
	scrollY = static_cast<float>(sm.getLastForumScroll(channelId));

	truncatedChannelName = getTruncatedRichText(channelName, 310.0f, 0.52f, 0.52f);
}

ForumScreen::~ForumScreen() { *aliveToken = false; }

void ForumScreen::onEnter() {
	Logger::log("Entered Forum Screen: %s", channelName.c_str());
	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	guildId = client.getGuildIdFromChannel(channelId);

	std::lock_guard<std::recursive_mutex> lock(client.getMutex());
	Discord::Channel channel = client.getChannel(channelId);
	channelTopic = channel.topic;
	channelType = channel.type;

	truncatedChannelName = getTruncatedRichText(channelName, 310.0f, 0.52f, 0.52f);

	fetchThreads();
}

void ForumScreen::onExit() {}

void ForumScreen::fetchThreads() {
	isLoading = true;
	Discord::DiscordClient::getInstance().fetchForumThreads(
	    channelId, [this, token = aliveToken](const std::vector<Discord::Channel> &fetchedThreads) {
		    if (!*token) {
			    return;
		    }

		    std::vector<Discord::Channel> active;
		    std::vector<Discord::Channel> archived;
		    for (const auto &t : fetchedThreads) {
			    if (t.is_archived) {
				    archived.push_back(t);
			    } else {
				    active.push_back(t);
			    }
		    }

		    auto sortThreads = [](const Discord::Channel &a, const Discord::Channel &b) {
			    bool aPinned = (a.flags & 2);
			    bool bPinned = (b.flags & 2);

			    if (aPinned != bPinned) {
				    return aPinned;
			    }

			    if (a.last_message_id.length() != b.last_message_id.length()) {
				    return a.last_message_id.length() > b.last_message_id.length();
			    }
			    return a.last_message_id > b.last_message_id;
		    };

		    std::sort(active.begin(), active.end(), sortThreads);
		    std::sort(archived.begin(), archived.end(), sortThreads);

		    activeThreadCount = static_cast<int>(active.size());

		    std::vector<Discord::Channel> allChannels = std::move(active);
		    allChannels.insert(allChannels.end(), archived.begin(), archived.end());

		    threads.clear();
		    threads.reserve(allChannels.size());
		    for (const auto &ch : allChannels) {
			    ThreadInfo info;
			    info.channel = ch;
			    threads.push_back(std::move(info));
		    }

		    if (threads.empty()) {
			    selectedIndex = -1;
		    } else {
			    selectedIndex = std::clamp(selectedIndex, 0, static_cast<int>(threads.size()) - 1);
		    }

		    rebuildLayout();
		    ensureSelectionVisible();
		    isLoading = false;
		    Utils::requestRedraw();
	    });
}

void ForumScreen::rebuildLayout() {
	cardYs.assign(threads.size(), 0.0f);
	cardHeights.assign(threads.size(), CARD_HEIGHT_COMPACT);
	archiveHeaderY = -1.0f;

	float y = HEADER_H + LIST_TOP_PAD;
	for (size_t i = 0; i < threads.size(); i++) {
		if (static_cast<int>(i) == activeThreadCount && activeThreadCount > 0 &&
		    activeThreadCount < static_cast<int>(threads.size())) {
			y += 4.0f;
			archiveHeaderY = y;
			y += ARCHIVE_HEADER_H;
		}
		float h = threads[i].channel.op_content.empty() ? CARD_HEIGHT_COMPACT : CARD_HEIGHT_FULL;
		cardYs[i] = y;
		cardHeights[i] = h;
		y += h + CARD_GAP;
	}

	contentHeight = threads.empty() ? 0.0f : (y - CARD_GAP + LIST_BOTTOM_PAD - HEADER_H);
	float viewH = TOP_SCREEN_HEIGHT - HEADER_H;
	float maxScroll = std::max(0.0f, contentHeight - viewH);
	scrollY = std::clamp(scrollY, 0.0f, maxScroll);
}

void ForumScreen::ensureSelectionVisible() {
	if (selectedIndex < 0 || selectedIndex >= static_cast<int>(cardYs.size())) {
		return;
	}
	float topBound = cardYs[selectedIndex] - 6.0f;
	if (selectedIndex == activeThreadCount && archiveHeaderY >= 0.0f) {
		topBound = archiveHeaderY - 4.0f;
	}
	float bottomBound = cardYs[selectedIndex] + cardHeights[selectedIndex] + 8.0f;
	float viewTop = HEADER_H + scrollY;
	float viewBottom = TOP_SCREEN_HEIGHT + scrollY;

	if (topBound < viewTop) {
		scrollY = topBound - HEADER_H;
	} else if (bottomBound > viewBottom) {
		scrollY = bottomBound - TOP_SCREEN_HEIGHT;
	}

	float maxScroll = std::max(0.0f, contentHeight - (TOP_SCREEN_HEIGHT - HEADER_H));
	scrollY = std::clamp(scrollY, 0.0f, maxScroll);
}

void ForumScreen::update() {
	u32 kDown = hidKeysDown();
	u32 kHeld = hidKeysHeld();

	if (kDown & KEY_B) {
		ScreenManager::getInstance().returnToPreviousScreen();
		return;
	}

	if (isLoading) {
		return;
	}

	if ((kDown | kHeld) & KEY_TOUCH) {
		touchPosition touch;
		hidTouchRead(&touch);

		if (kDown & KEY_TOUCH) {
			isDraggingBottom = true;
			lastTouch = touch;
		} else if (isDraggingBottom) {
			float dy = touch.py - lastTouch.py;
			bottomScrollY -= dy;
			lastTouch = touch;
		}
	} else {
		isDraggingBottom = false;
	}

	u32 moveDir = 0;
	if (kDown & KEY_DOWN) {
		moveDir = KEY_DOWN;
	} else if (kDown & KEY_UP) {
		moveDir = KEY_UP;
	} else if ((kHeld & KEY_DOWN) && (--repeatTimer <= 0)) {
		moveDir = KEY_DOWN;
		repeatTimer = REPEAT_DELAY_CONTINUOUS;
	} else if ((kHeld & KEY_UP) && (--repeatTimer <= 0)) {
		moveDir = KEY_UP;
		repeatTimer = REPEAT_DELAY_CONTINUOUS;
	}

	if (kDown & (KEY_DOWN | KEY_UP)) {
		repeatTimer = REPEAT_DELAY_INITIAL;
		lastKey = (kDown & KEY_DOWN) ? KEY_DOWN : KEY_UP;
	}
	if (!(kHeld & (KEY_DOWN | KEY_UP))) {
		lastKey = 0;
	}

	int prevIndex = selectedIndex;
	if (!threads.empty()) {
		if (moveDir & KEY_DOWN) {
			selectedIndex = std::min(static_cast<int>(threads.size()) - 1, selectedIndex + 1);
		} else if (moveDir & KEY_UP) {
			selectedIndex = std::max(0, selectedIndex - 1);
		} else if (kDown & KEY_R) {
			selectedIndex = std::min(static_cast<int>(threads.size()) - 1, selectedIndex + 3);
		} else if (kDown & KEY_L) {
			selectedIndex = std::max(0, selectedIndex - 3);
		}
	}

	if (selectedIndex != prevIndex) {
		ensureSelectionVisible();
		auto &sm = ScreenManager::getInstance();
		sm.setLastForumIndex(channelId, selectedIndex);
		sm.setLastForumScroll(channelId, static_cast<int>(scrollY));
	}

	if ((kDown & KEY_A) && selectedIndex >= 0 && selectedIndex < static_cast<int>(threads.size())) {
		const auto &thread = threads[selectedIndex].channel;
		Discord::DiscordClient::getInstance().setSelectedChannelId(thread.id);
		ScreenManager::getInstance().pushScreen(ScreenType::MESSAGES);
	}
}

void ForumScreen::renderTop(C3D_RenderTarget *target) {
	C2D_SceneBegin(target);
	C2D_TargetClear(target, ScreenManager::colorBackground());

	u32 textCol = ScreenManager::colorText();
	u32 mutedCol = ScreenManager::colorTextMuted();
	u32 sepCol = forumWithAlpha(ScreenManager::colorSeparator(), 55);

	if (isLoading) {
		drawCenteredText(120.0f, 0.5f, 0.55f, 0.55f, mutedCol, TR("forum.loading"), TOP_SCREEN_WIDTH);
	} else if (threads.empty()) {
		drawCenteredText(120.0f, 0.5f, 0.55f, 0.55f, mutedCol, TR("forum.no_threads"), TOP_SCREEN_WIDTH);
	} else {
		if (archiveHeaderY >= 0.0f) {
			float ay = archiveHeaderY - scrollY;
			if (ay + ARCHIVE_HEADER_H > HEADER_H && ay < TOP_SCREEN_HEIGHT) {
				C2D_DrawRectSolid(CARD_X + 2.0f, ay + 2.0f, 0.30f, CARD_WIDTH - 4.0f, 1.0f, sepCol);
				drawText(CARD_X + 4.0f, ay + 6.0f, 0.32f, 0.38f, 0.38f, mutedCol, TR("forum.archived"));
			}
		}

		for (size_t i = 0; i < threads.size(); ++i) {
			float cy = cardYs[i] - scrollY;
			float ch = cardHeights[i];
			if (cy + ch <= HEADER_H) {
				continue;
			}
			if (cy >= TOP_SCREEN_HEIGHT) {
				break;
			}
			renderThreadCard(static_cast<int>(i), cy, ch);
		}

		float viewH = TOP_SCREEN_HEIGHT - HEADER_H;
		if (contentHeight > viewH + 1.0f) {
			float maxScroll = contentHeight - viewH;
			float trackY = HEADER_H + 6.0f;
			float trackH = viewH - 12.0f;
			float thumbH = std::max(18.0f, trackH * (viewH / contentHeight));
			float thumbY = trackY + (trackH - thumbH) * std::clamp(scrollY / maxScroll, 0.0f, 1.0f);
			drawRoundedRect(391.0f, thumbY, 0.50f, 3.0f, thumbH, 1.5f, forumWithAlpha(mutedCol, 150));
		}
	}

	C2D_DrawRectSolid(0.0f, 0.0f, 0.75f, TOP_SCREEN_WIDTH, HEADER_H, ScreenManager::colorHeaderGlass());
	C2D_DrawRectSolid(0.0f, HEADER_H - 1.0f, 0.76f, TOP_SCREEN_WIDTH, 1.0f, ScreenManager::colorHeaderBorder());
	drawCenteredRichText(4.0f, 0.80f, 0.52f, 0.52f, textCol, truncatedChannelName, TOP_SCREEN_WIDTH);

	if (!isLoading && !threads.empty()) {
		std::string countStr = std::to_string(threads.size());
		float cw = measureText(countStr, 0.38f, 0.38f);
		drawText(TOP_SCREEN_WIDTH - cw - 12.0f, 7.0f, 0.80f, 0.38f, 0.38f, mutedCol, countStr);
	}
}

void ForumScreen::renderBottom(C3D_RenderTarget *target) {
	C2D_SceneBegin(target);
	C2D_TargetClear(target, ScreenManager::colorBackgroundDark());

	float headerX = 35.0f;

	std::string iconPath = channelType == 15 ? "romfs:/discord-icons/forum.png" : "romfs:/discord-icons/thread.png";
	C3D_Tex *icon = UI::ImageManager::getInstance().getLocalImage(iconPath);
	if (icon) {
		float iconSize = 18.0f;
		Tex3DS_SubTexture subtex = {(u16)icon->width, (u16)icon->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image img = {icon, &subtex};

		C2D_ImageTint tint;
		C2D_PlainImageTint(&tint, ScreenManager::colorText(), 1.0f);

		C2D_DrawImageAt(img, 35.0f, 9.0f, 0.5f, &tint, iconSize / icon->width, iconSize / icon->height);
		headerX = 35.0f + iconSize + 5.0f;
	} else {
		drawText(35.0f, 10.0f, 0.5f, 0.6f, 0.6f, ScreenManager::colorTextMuted(), "#");
		headerX = 50.0f;
	}

	std::string dispNameBottom = getTruncatedRichText(channelName, 310.0f - headerX, 0.6f, 0.6f);

	drawRichText(headerX, 10.0f, 0.5f, 0.6f, 0.6f, ScreenManager::colorText(), dispNameBottom);

	C2D_DrawRectSolid(10, 32, 0.5f, 320 - 20, 1, ScreenManager::colorSeparator());

	std::string displayTopic = channelTopic.empty() ? TR("common.no_topic") : channelTopic;

	float topicY = 40.0f;

	auto topicLayout = UI::MarkdownRenderer::get(displayTopic, 300.0f, 0.4f, 13.0f / 0.4f);
	float contentHeight = 15.0f + UI::MarkdownRenderer::heightOf(*topicLayout, -1);
	float viewHeight = 240.0f - 40.0f - 25.0f;
	float maxScroll = std::max(0.0f, contentHeight - viewHeight);
	bottomScrollY = std::clamp(bottomScrollY, 0.0f, maxScroll);
	UI::drawScrollbar(maxScroll, bottomScrollY, 40.0f, viewHeight);

	topicY -= bottomScrollY;

	drawText(10.0f, topicY, 0.4f, 0.45f, 0.45f, ScreenManager::colorSelection(), TR("forum.topic_label"));
	topicY += 15.0f;

	UI::MarkdownRenderer::draw(*topicLayout, 10.0f, topicY, 0.4f, ScreenManager::colorText(), -1);
	topicY += UI::MarkdownRenderer::heightOf(*topicLayout, -1);

	C2D_DrawRectSolid(0, 0, 0.45f, 320, 33, ScreenManager::colorBackgroundDark());
	C2D_DrawRectSolid(0, 240.0f - 25.0f, 0.45f, 320, 25.0f, ScreenManager::colorBackgroundDark());

	float controlsY = 240.0f - 25.0f;

	drawText(10.0f, controlsY, 0.5f, 0.4f, 0.4f, ScreenManager::colorTextMuted(),
	         "\uE079\uE07A: " + TR("common.navigate") + "  \uE000: " + TR("common.open") +
	             "  \uE001: " + TR("common.back"));
}

void ForumScreen::renderThreadCard(int index, float y, float h) {
	bool isSelected = (index == selectedIndex);
	const auto &info = threads[index];
	const auto &thread = info.channel;

	u32 bgColor = isSelected ? ScreenManager::colorBackgroundLight() : ScreenManager::colorBackgroundDark();
	u32 textCol = ScreenManager::colorText();
	u32 mutedCol = ScreenManager::colorTextMuted();
	u32 selCol = ScreenManager::colorSelection();

	drawRoundedRect(CARD_X, y, 0.30f, CARD_WIDTH, h, CARD_RADIUS, bgColor);

	float padX = 12.0f;
	float rightEdge = CARD_X + CARD_WIDTH - padX;
	float row1Y = y + 7.0f;

	std::string timeStr;
	if (!thread.last_message_id.empty()) {
		time_t timestampSec = MessageUtils::snowflakeToTimestamp(thread.last_message_id);
		if (timestampSec > 0) {
			timeStr = MessageUtils::getRelativeTime(timestampSec);
		}
	}
	float timeW = timeStr.empty() ? 0.0f : measureText(timeStr, 0.36f, 0.36f);
	if (!timeStr.empty()) {
		drawText(rightEdge - timeW, row1Y + 2.0f, 0.38f, 0.36f, 0.36f, mutedCol, timeStr);
	}

	float titleX = CARD_X + padX;
	bool isPinned = (thread.flags & 2) != 0;
	if (isPinned) {
		C3D_Tex *pinIcon = UI::ImageManager::getInstance().getLocalImage("romfs:/discord-icons/pin.png");
		if (pinIcon) {
			float pinSize = 12.0f;
			Tex3DS_SubTexture subtex = {(u16)pinIcon->width, (u16)pinIcon->height, 0.0f, 1.0f, 1.0f, 0.0f};
			C2D_Image img = {pinIcon, &subtex};
			C2D_ImageTint tint;
			C2D_PlainImageTint(&tint, selCol, 1.0f);
			C2D_DrawImageAt(img, titleX, row1Y + 2.0f, 0.38f, &tint, pinSize / pinIcon->width,
			                pinSize / pinIcon->height);
			titleX += pinSize + 5.0f;
		}
	}

	float maxTitleW = std::max(20.0f, (rightEdge - (timeW > 0.0f ? timeW + 10.0f : 0.0f)) - titleX);
	if (info.cachedTitleW != maxTitleW) {
		info.truncatedTitle = getTruncatedRichText(thread.name, maxTitleW, 0.50f, 0.50f);
		info.cachedTitleW = maxTitleW;
	}
	u32 titleColor = thread.is_archived ? mutedCol : textCol;
	drawRichText(titleX, row1Y, 0.38f, 0.50f, 0.50f, titleColor, info.truncatedTitle);

	if (!thread.op_content.empty()) {
		float row2Y = y + 26.0f;
		float previewX = CARD_X + padX;

		if (!info.authorResolved) {
			info.cachedDisplayName = thread.owner_name;
			info.cachedNameColor = textCol;
			if (!thread.owner_id.empty()) {
				Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
				Discord::User tempUser;
				tempUser.id = thread.owner_id;
				tempUser.username = thread.owner_name;
				info.cachedDisplayName = client.getMemberDisplayName(guildId, thread.owner_id, tempUser);
				int roleColor = client.getRoleColor(guildId, thread.owner_id);
				if (roleColor != 0) {
					info.cachedNameColor =
					    C2D_Color32((roleColor >> 16) & 0xFF, (roleColor >> 8) & 0xFF, roleColor & 0xFF, 255);
				}
			}
			info.authorResolved = true;
		}

		if (!info.cachedDisplayName.empty()) {
			std::string authorStr = getTruncatedText(info.cachedDisplayName, 100.0f, 0.40f, 0.40f);
			drawText(previewX, row2Y, 0.38f, 0.40f, 0.40f, info.cachedNameColor, authorStr);
			previewX += measureText(authorStr, 0.40f, 0.40f);
			drawText(previewX, row2Y, 0.38f, 0.40f, 0.40f, mutedCol, ": ");
			previewX += measureText(": ", 0.40f, 0.40f);
		}

		float maxPrevW = std::max(10.0f, rightEdge - previewX);
		if (info.cachedPreviewW != maxPrevW) {
			std::string preview = thread.op_content;
			std::replace(preview.begin(), preview.end(), '\n', ' ');
			info.truncatedPreview = getTruncatedText(preview, maxPrevW, 0.40f, 0.40f);
			info.cachedPreviewW = maxPrevW;
		}
		drawText(previewX, row2Y, 0.38f, 0.40f, 0.40f, mutedCol, info.truncatedPreview);
	}

	float row3Y = y + h - 16.0f;
	float metaX = CARD_X + padX;
	C3D_Tex *chatIcon = UI::ImageManager::getInstance().getLocalImage("romfs:/discord-icons/chat.png");
	if (chatIcon) {
		float iconSize = 11.0f;
		Tex3DS_SubTexture subtex = {(u16)chatIcon->width, (u16)chatIcon->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image img = {chatIcon, &subtex};
		C2D_ImageTint tint;
		C2D_PlainImageTint(&tint, mutedCol, 1.0f);
		C2D_DrawImageAt(img, metaX, row3Y + 1.0f, 0.38f, &tint, iconSize / chatIcon->width,
		                iconSize / chatIcon->height);
		metaX += iconSize + 4.0f;
	}
	drawText(metaX, row3Y, 0.38f, 0.38f, 0.38f, mutedCol, std::to_string(thread.message_count));
}

} // namespace UI
