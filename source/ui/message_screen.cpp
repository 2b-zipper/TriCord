#include "ui/message_screen.h"
#include "core/config.h"
#include "core/i18n.h"
#include "discord/avatar_cache.h"
#include "discord/discord_client.h"
#include "discord/voice_client.h"
#include "log.h"
#include "ui/emoji_manager.h"
#include "ui/image_manager.h"
#include "ui/voice_controls.h"
#include "ui/voice_popup.h"
#include "ui/markdown_renderer.h"
#include "ui/screen_manager.h"
#include "utils/message_utils.h"
#include "utils/redraw.h"
#include "utils/utf8_utils.h"
#include <3ds.h>
#include <algorithm>
#include <citro2d.h>
#include <cmath>
#include <ctime>

#include <mutex>
#include <unordered_map>
#include <vector>

namespace {

using EmbedLayout = UI::MessageScreen::EmbedLayout;

const char *dmStatusIconPath(const Discord::UserPresence &p) {
	switch (p.status) {
	case Discord::UserStatus::ONLINE:
		return p.mobileOnly ? "romfs:/discord-icons/status/mobile.png" : "romfs:/discord-icons/status/online.png";
	case Discord::UserStatus::IDLE:
		return "romfs:/discord-icons/status/idle.png";
	case Discord::UserStatus::DND:
		return "romfs:/discord-icons/status/donotdisturb.png";
	default:
		return "romfs:/discord-icons/status/offline.png";
	}
}

std::string dmStatusLabel(Discord::UserStatus status) {
	switch (status) {
	case Discord::UserStatus::ONLINE:
		return TR("status.online");
	case Discord::UserStatus::IDLE:
		return TR("status.idle");
	case Discord::UserStatus::DND:
		return TR("status.dnd");
	default:
		return "Offline";
	}
}

EmbedLayout getEmbedLayout(const Discord::Embed &embed, float maxWidth) {
	EmbedLayout l;
	l.hasImage = !embed.image_url.empty();
	l.hasThumbnail = !embed.thumbnail_url.empty();
	l.hasMedia = l.hasImage || l.hasThumbnail || !embed.gif_url.empty();
	l.isLargeThumbnail = (l.hasThumbnail && embed.thumbnail_width >= 160 &&
	                      (float)embed.thumbnail_width > (float)embed.thumbnail_height * 1.2f);
	l.isMedia = (embed.type == "image" || embed.type == "gifv" || embed.type == "video" || embed.type == "article" ||
	             l.isLargeThumbnail);
	l.isSimpleMedia = l.isMedia && embed.title.empty() && embed.description.empty() && embed.fields.empty() &&
	                  embed.author_name.empty() && l.hasMedia;
	l.showThumbnailOnRight = !l.isSimpleMedia && l.hasThumbnail && !l.isMedia;
	l.pixelWidth = maxWidth - (l.showThumbnailOnRight ? 76.0f : 16.0f);
	return l;
}

std::string embedMediaUrl(const Discord::Embed &embed, const EmbedLayout &layout) {
	const bool hasStill = layout.hasImage || layout.hasThumbnail;
	if (!embed.gif_url.empty() && (!hasStill || !UI::ImageManager::getInstance().getImageInfo(embed.gif_url).failed)) {
		return embed.gif_url;
	}
	if (layout.hasImage) {
		return embed.image_proxy_url.empty() ? embed.image_url : embed.image_proxy_url;
	}
	return embed.thumbnail_proxy_url.empty() ? embed.thumbnail_url : embed.thumbnail_proxy_url;
}

bool isImageAttachment(const Discord::Attachment &attach) {
	return attach.content_type.find("image/") != std::string::npos ||
	       attach.filename.find(".png") != std::string::npos || attach.filename.find(".jpg") != std::string::npos ||
	       attach.filename.find(".jpeg") != std::string::npos || attach.filename.find(".gif") != std::string::npos;
}

void markDrawnIfVisible(const UI::ImageManager::ImageInfo &info, float y, float height) {
	if (y + height > 0.0f && y < 240.0f) {
		UI::ImageManager::getInstance().markDrawn(info.animation);
	}
}

constexpr float STICKER_SIZE = 100.0f;
constexpr int STICKER_FORMAT_APNG = 2;
constexpr int STICKER_FORMAT_LOTTIE = 3;
constexpr int STICKER_FORMAT_GIF = 4;

std::string stickerUrl(const Discord::Sticker &sticker) {
	const char *ext = sticker.format_type == STICKER_FORMAT_LOTTIE ? ".json"
	                  : sticker.format_type == STICKER_FORMAT_GIF  ? ".gif"
	                                                               : ".png";
	return "https://cdn.discordapp.com/stickers/" + sticker.id + ext;
}

void prefetchSticker(const Discord::Sticker &sticker, Network::RequestPriority priority) {
	const bool animated = sticker.format_type == STICKER_FORMAT_APNG || sticker.format_type == STICKER_FORMAT_LOTTIE;
	const int dim = animated ? (int)STICKER_SIZE : 160;
	UI::ImageManager::getInstance().prefetch(stickerUrl(sticker), dim, dim, priority);
}

} // namespace

namespace UI {

namespace {
bool pollEnded(const Discord::Poll &poll);

static std::unordered_map<std::string, std::string> channelDrafts;

constexpr float BLOCK_GAP = 4.0f;
constexpr float BLOCK_WIDTH = 400.0f - 42.0f - 10.0f;
constexpr float BUTTON_H = 20.0f;
constexpr float BUTTON_PAD = 8.0f;
constexpr float BUTTON_GAP = 4.0f;
constexpr float BUTTON_SCALE = 0.4f;
constexpr float BUTTON_EMOJI = 14.0f;
constexpr float BUTTON_LINK_ICON = 12.0f;
constexpr u32 COLOR_NEUTRAL = C2D_Color32(78, 80, 88, 255);
constexpr float SELECT_H = 22.0f;
constexpr float EPHEMERAL_NOTE_H = 12.0f;
constexpr float SELECT_MAX_W = 260.0f;
constexpr float CONTAINER_PAD = 6.0f;
constexpr float CONTAINER_BAR = 4.0f;
constexpr float THUMBNAIL_SIZE = 64.0f;
constexpr float ACCESSORY_GAP = 6.0f;
constexpr int PICKER_ROWS = 7;
constexpr float PICKER_ROW_H = 26.0f;
constexpr uint64_t INTERACTION_TIMEOUT_MS = 15000;

std::string attachmentUrl(const Discord::Attachment &attach) {
	return attach.proxy_url.empty() ? attach.url : attach.proxy_url;
}

void fitAttachment(const Discord::Attachment &attach, const ImageManager::ImageInfo &info, float maxWidth, float &drawW,
                   float &drawH) {
	const float mediaMaxWidth = std::min(maxWidth, 330.0f);
	const float maxHeight = 260.0f;

	int imgW = attach.width;
	int imgH = attach.height;
	if (info.tex && (imgW <= 0 || imgH <= 0)) {
		imgW = info.originalW;
		imgH = info.originalH;
	}

	if (imgW > 0 && imgH > 0) {
		float aspect = (float)imgW / imgH;
		drawW = std::min((float)imgW, mediaMaxWidth);
		if (imgW > 160) {
			drawW = mediaMaxWidth;
		}

		drawH = drawW / aspect;
		if (drawH > maxHeight) {
			drawH = maxHeight;
			drawW = drawH * aspect;
		}
	} else {
		drawW = std::min(mediaMaxWidth, 160.0f);
		drawH = drawW * 0.75f;
	}
}

float attachmentHeight(const Discord::Attachment &attach, float maxWidth) {
	if (!isImageAttachment(attach)) {
		return 12.0f;
	}
	float drawW = 0.0f;
	float drawH = 0.0f;
	fitAttachment(attach, ImageManager::getInstance().getImageInfo(attachmentUrl(attach)), maxWidth, drawW, drawH);
	return drawH + 4.0f;
}

void drawAttachmentImage(const Discord::Attachment &attach, const ImageManager::ImageInfo &info, float x, float y,
                         float w, float h, bool hidden) {
	if (hidden) {
		const std::string label = TR("message.spoiler");
		C2D_DrawRectSolid(x, y, 0.5f, w, h, COLOR_NEUTRAL);
		drawText(x + (w - measureText(label, 0.35f, 0.35f)) / 2.0f, y + (h / 2.0f) - 6.0f, 0.5f, 0.35f, 0.35f,
		         ScreenManager::colorWhite(), label);
	} else if (info.tex) {
		float uMax = (float)info.originalW / info.tex->width;
		float vMax = (float)info.originalH / info.tex->height;
		Tex3DS_SubTexture subtex = {(u16)info.originalW, (u16)info.originalH, 0.0f, 1.0f, uMax, 1.0f - vMax};

		const C2D_Image img = {info.tex, &subtex};
		C2D_DrawImageAt(img, x, y, 0.5f, nullptr, w / info.originalW, h / info.originalH);
		markDrawnIfVisible(info, y, h);
	} else if (info.failed) {
		u32 errorBg = (Config::getInstance().getThemeType() == 1) ? C2D_Color32(255, 235, 235, 255)
		                                                          : C2D_Color32(60, 40, 40, 255);
		C2D_DrawRectSolid(x, y, 0.5f, w, h, errorBg);
		drawText(x + 5, y + (h / 2) - 6, 0.5f, 0.3f, 0.3f, ScreenManager::colorError(), TR("message.image_failed"));
	} else {
		ImageManager::getInstance().prefetch(attachmentUrl(attach), attach.width, attach.height,
		                                     Network::RequestPriority::INTERACTIVE);

		C2D_DrawRectSolid(x, y, 0.5f, w, h, ScreenManager::colorBackgroundDark());
		drawText(x + 5, y + (h / 2) - 6, 0.5f, 0.3f, 0.3f, ScreenManager::colorTextMuted(), TR("common.loading"));
	}
}

void drawThumbnail(const Discord::Attachment &attach, float x, float y, bool hidden) {
	const auto info = ImageManager::getInstance().getImageInfo(attachmentUrl(attach));
	const int imgW = attach.width > 0 ? attach.width : info.originalW;
	const int imgH = attach.height > 0 ? attach.height : info.originalH;

	float w = THUMBNAIL_SIZE;
	float h = THUMBNAIL_SIZE;
	if (imgW > 0 && imgH > 0) {
		const float scale = THUMBNAIL_SIZE / std::max(imgW, imgH);
		w = imgW * scale;
		h = imgH * scale;
	}
	drawAttachmentImage(attach, info, x + THUMBNAIL_SIZE - w, y, w, h, hidden);
}

void drawReplyArrow(float x, float y) {
	std::string arrowPath = "romfs:/discord-icons/curve.png";
	auto arrowInfo = ImageManager::getInstance().getImageInfo(arrowPath);
	if (!arrowInfo.tex || arrowInfo.failed) {
		ImageManager::getInstance().getLocalImage(arrowPath, true);
		arrowInfo = ImageManager::getInstance().getImageInfo(arrowPath);
	}

	if (arrowInfo.tex) {
		float iconSize = 8.0f;
		float uMax = (float)arrowInfo.originalW / arrowInfo.tex->width;
		float vMax = (float)arrowInfo.originalH / arrowInfo.tex->height;
		Tex3DS_SubTexture subtex = {(u16)arrowInfo.originalW, (u16)arrowInfo.originalH, 0.0f, 1.0f, uMax, 1.0f - vMax};
		C2D_Image img = {arrowInfo.tex, &subtex};
		C2D_DrawImageAt(img, x + 1.0f, y + 2.0f, 0.5f, nullptr, iconSize / arrowInfo.originalW,
		                iconSize / arrowInfo.originalH);
	} else {
		drawText(x, y, 0.5f, 0.35f, 0.35f, ScreenManager::colorTextMuted(), "↳ ");
	}
}

void collectControls(std::vector<Discord::MessageBlock> &blocks, std::vector<Discord::MessageControl *> &out) {
	for (auto &block : blocks) {
		for (auto &control : block.controls) {
			out.push_back(&control);
		}
		collectControls(block.children, out);
	}
}

bool blocksHaveSpoiler(const std::vector<Discord::MessageBlock> &blocks) {
	for (const auto &block : blocks) {
		if (block.spoiler || block.text.find("||") != std::string::npos || blocksHaveSpoiler(block.children)) {
			return true;
		}
	}
	return false;
}

size_t blocksFingerprint(const std::vector<Discord::MessageBlock> &blocks) {
	size_t fp = blocks.size();
	const auto mix = [&fp](size_t v) { fp = fp * 31 + v; };
	for (const auto &block : blocks) {
		mix(std::hash<std::string>{}(block.text));
		mix((size_t)block.kind + block.attachments.size() * 8);
		for (const auto &control : block.controls) {
			mix(std::hash<std::string>{}(control.label) + (size_t)control.type);
		}
		mix(blocksFingerprint(block.children));
	}
	return fp;
}

bool hasEmoji(const Discord::Emoji &emoji) { return !emoji.name.empty() || !emoji.id.empty(); }

u32 dimmed(u32 color) { return (color & 0x00FFFFFF) | 0x80000000; }

u32 messageHighlight(bool ephemeral, bool selected) {
	const bool light = Config::getInstance().getThemeType() == 1;
	if (ephemeral) {
		if (light) {
			return selected ? C2D_Color32(232, 240, 255, 255) : C2D_Color32(218, 227, 252, 255);
		}
		return selected ? C2D_Color32(55, 62, 98, 255) : C2D_Color32(40, 47, 83, 255);
	}
	if (light) {
		return selected ? C2D_Color32(255, 244, 194, 255) : C2D_Color32(250, 234, 184, 255);
	}
	return selected ? C2D_Color32(80, 69, 45, 255) : C2D_Color32(65, 54, 30, 255);
}

u32 buttonColor(const Discord::MessageControl &control) {
	if (control.style == Discord::ButtonStyle::PRIMARY) {
		return ScreenManager::colorAccent();
	}
	if (control.style == Discord::ButtonStyle::SUCCESS) {
		return ScreenManager::colorSuccess();
	}
	if (control.style == Discord::ButtonStyle::DANGER) {
		return ScreenManager::colorError();
	}
	return COLOR_NEUTRAL;
}

std::string buttonLabel(const Discord::MessageControl &control) {
	return control.style == Discord::ButtonStyle::PREMIUM ? TR("message.premium_button") : control.label;
}

float buttonWidth(const Discord::MessageControl &control, float maxWidth) {
	float width = BUTTON_PAD * 2.0f + measureRichText(buttonLabel(control), BUTTON_SCALE, BUTTON_SCALE);
	if (hasEmoji(control.emoji)) {
		width += BUTTON_EMOJI + (control.label.empty() ? 0.0f : 3.0f);
	}
	if (control.style == Discord::ButtonStyle::LINK) {
		width += BUTTON_LINK_ICON;
	}
	return std::min(width, maxWidth);
}

std::string tailTruncateRichText(const std::string &text, float maxW, float scale) {
	std::string clean = text;
	std::replace(clean.begin(), clean.end(), '\n', ' ');
	std::replace(clean.begin(), clean.end(), '\r', ' ');
	if (measureRichText(clean, scale, scale) <= maxW) {
		return clean;
	}

	std::vector<size_t> offsets;
	size_t cursor = 0;
	while (cursor < clean.length()) {
		offsets.push_back(cursor);
		if (Utils::Utf8::isEmojiStart(clean, cursor)) {
			Utils::Utf8::getEmojiSequence(clean, cursor);
		} else {
			Utils::Utf8::decodeNext(clean, cursor);
		}
	}

	int low = 0;
	int high = (int)offsets.size() - 1;
	int best = high;
	while (low <= high) {
		int mid = low + (high - low) / 2;
		std::string test = "..." + clean.substr(offsets[mid]);
		if (measureRichText(test, scale, scale) <= maxW) {
			best = mid;
			high = mid - 1;
		} else {
			low = mid + 1;
		}
	}
	return "..." + clean.substr(offsets[best]);
}

constexpr float COMPOSER_TEXT_SCALE = 0.42f;
constexpr float COMPOSER_LINE_H = 14.5f;
constexpr float COMPOSER_PAD_Y = 7.0f;
constexpr int COMPOSER_MAX_LINES = 5;
constexpr float COMPOSER_EXPANDED_MIN_H = 54.0f;

bool draftOverflowsSingleLine(const std::string &text, float maxW, float scale) {
	if (text.find('\n') != std::string::npos || text.find('\r') != std::string::npos) {
		return true;
	}
	return measureRichText(text, scale, scale) > maxW;
}

std::string flattenSingleLine(const std::string &text, size_t from) {
	std::string out;
	out.reserve(text.size() - std::min(from, text.size()));
	for (size_t i = from; i < text.size(); i++) {
		char c = text[i];
		if (c == '\r') {
			continue;
		}
		out.push_back(c == '\n' ? ' ' : c);
	}
	return out;
}

std::vector<std::string> wrapDraftRichText(const std::string &text, float maxW, float scale, int maxLines) {
	std::vector<std::string> lines;
	if (maxLines <= 0) {
		return lines;
	}

	size_t paraStart = 0;
	while (paraStart <= text.size()) {
		size_t nl = text.find('\n', paraStart);
		size_t paraEnd = (nl == std::string::npos) ? text.size() : nl;
		std::string para;
		para.reserve(paraEnd - paraStart);
		for (size_t i = paraStart; i < paraEnd; i++) {
			if (text[i] != '\r') {
				para.push_back(text[i]);
			}
		}

		std::string current;
		size_t lastSpaceInCurrent = std::string::npos;
		size_t cursor = 0;

		while (cursor < para.size()) {
			size_t unitStart = cursor;
			if (Utils::Utf8::isEmojiStart(para, cursor)) {
				Utils::Utf8::getEmojiSequence(para, cursor);
			} else {
				Utils::Utf8::decodeNext(para, cursor);
			}
			std::string unit = para.substr(unitStart, cursor - unitStart);
			std::string candidate = current + unit;

			if (!current.empty() && measureRichText(candidate, scale, scale) > maxW) {
				if ((int)lines.size() == maxLines - 1) {
					std::string rest = flattenSingleLine(para, unitStart);
					if (nl != std::string::npos) {
						rest += " " + flattenSingleLine(text, nl + 1);
					}
					lines.push_back(getTruncatedRichText(current + rest, maxW, scale, scale));
					return lines;
				}

				if (lastSpaceInCurrent != std::string::npos) {
					lines.push_back(current.substr(0, lastSpaceInCurrent));
					current = current.substr(lastSpaceInCurrent + 1);
					if (unit == " " && current.empty()) {
						lastSpaceInCurrent = std::string::npos;
						continue;
					}
					current += unit;
					lastSpaceInCurrent = (unit == " ") ? current.size() - 1 : current.rfind(' ');
				} else {
					lines.push_back(current);
					current = (unit == " ") ? "" : unit;
					lastSpaceInCurrent = std::string::npos;
				}
				continue;
			}

			current = std::move(candidate);
			if (unit == " ") {
				lastSpaceInCurrent = current.size() - 1;
			}
		}

		lines.push_back(current);
		if (nl == std::string::npos) {
			break;
		}
		if ((int)lines.size() >= maxLines) {
			if (nl + 1 < text.size()) {
				std::string rest = flattenSingleLine(text, nl + 1);
				lines.back() = getTruncatedRichText(lines.back() + " " + rest, maxW, scale, scale);
			}
			return lines;
		}
		paraStart = nl + 1;
	}

	if (lines.empty()) {
		lines.push_back("");
	}
	return lines;
}

void drawComposerChevron(float cx, float cy, float z, bool pointUp, u32 color) {
	constexpr float halfW = 3.8f;
	constexpr float halfH = 2.2f;
	float dir = pointUp ? -1.0f : 1.0f;
	float tipY = cy + dir * halfH;
	float sideY = cy - dir * halfH;
	C2D_DrawLine(cx - halfW, sideY, color, cx, tipY, color, 1.5f, z);
	C2D_DrawLine(cx, tipY, color, cx + halfW, sideY, color, 1.5f, z);
}

constexpr uint32_t SWKBD_EMOJI_SLOT_BASE = 0xE100;
constexpr size_t SWKBD_EMOJI_SLOT_MAX = 1800;

std::string encodeEmojisForSwkbd(const std::string &text, std::vector<std::string> &slots) {
	std::string out;
	out.reserve(text.size());
	size_t cursor = 0;
	while (cursor < text.size()) {
		size_t start = cursor;
		size_t probe = cursor;
		uint32_t cp = Utils::Utf8::decodeNext(text, probe);

		if (Utils::Utf8::isEmojiStart(text, start) || cp > 0xFFFF) {
			std::string seq = Utils::Utf8::getEmojiSequence(text, cursor);
			if (slots.size() < SWKBD_EMOJI_SLOT_MAX) {
				uint32_t token = SWKBD_EMOJI_SLOT_BASE + (uint32_t)slots.size();
				slots.push_back(std::move(seq));
				out += Utils::Utf8::encode(token);
			} else {
				out += seq;
			}
		} else {
			out.append(text, start, probe - start);
			cursor = probe;
		}
	}
	return out;
}

std::string decodeEmojisFromSwkbd(const std::string &text, const std::vector<std::string> &slots) {
	if (slots.empty()) {
		return text;
	}
	std::string out;
	out.reserve(text.size());
	size_t cursor = 0;
	while (cursor < text.size()) {
		size_t start = cursor;
		uint32_t cp = Utils::Utf8::decodeNext(text, cursor);
		if (cp >= SWKBD_EMOJI_SLOT_BASE && (cp - SWKBD_EMOJI_SLOT_BASE) < (uint32_t)slots.size()) {
			out += slots[cp - SWKBD_EMOJI_SLOT_BASE];
		} else {
			out.append(text, start, cursor - start);
		}
	}
	return out;
}
} // namespace

MessageScreen::MessageScreen(const std::string &channelId, const std::string &channelName)
    : channelId(channelId), channelName(channelName), channelType(0), rulesChannelId(""), selectedIndex(0),
      isLoading(true), isFetchingHistory(false), requestHistoryFetch(false), scrollInitialized(false),
      showNewMessageIndicator(false), newMessageCount(0), isForumView(false), hasMoreHistory(true), targetScrollY(0.0f),
      currentScrollY(0.0f), totalContentHeight(0.0f), isMenuOpen(false), menuIndex(0),
      bottomMode(BottomScreenMode::TOPIC) {
	emojiPicker = std::make_unique<EmojiPicker>();
	emojiPicker->setOnEmojiSelected([this](const std::string &name) {
		if (emojiPicker->getMode() == EmojiPicker::Mode::INPUT) {
			auto &draft = channelDrafts[this->channelId];
			if (draft.size() + name.size() <= 1990) {
				draft += name;
				Discord::DiscordClient::getInstance().triggerTypingIndicator(this->channelId);
			}
			return;
		}
		if (selectedIndex < 0 || selectedIndex >= (int)messages.size()) {
			return;
		}
		const auto &msg = messages[selectedIndex];
		Discord::Emoji emoji;
		emoji.name = name;
		for (const auto &r : msg.reactions) {
			if (r.me && r.emoji.matches(emoji)) {
				Discord::DiscordClient::getInstance().removeReaction(this->channelId, msg.id, r.emoji);
				return;
			}
		}
		Discord::DiscordClient::getInstance().addReaction(this->channelId, msg.id, emoji);
	});
	emojiPicker->setOnBackspace([this]() { popLastDraftUnit(); });
	emojiPicker->setOnSend([this]() {
		auto it = channelDrafts.find(this->channelId);
		if (it == channelDrafts.end() || it->second.empty()) {
			return;
		}
		std::string draft = it->second;
		if (sendMessageText(draft)) {
			bottomMode = BottomScreenMode::TOPIC;
		}
	});
	emojiPicker->setOnClosed([this]() { bottomMode = BottomScreenMode::TOPIC; });

	aliveToken = std::make_shared<bool>(true);
	Logger::log("MessageScreen initialized for channel: %s", channelName.c_str());
}

MessageScreen::~MessageScreen() {
	*aliveToken = false;
	std::lock_guard<std::recursive_mutex> clientLock(Discord::DiscordClient::getInstance().getMutex());
	std::lock_guard<std::recursive_mutex> lock(messageMutex);
	Discord::DiscordClient::getInstance().setMessageCallback(nullptr);
	Discord::DiscordClient::getInstance().setMessageUpdateCallback(nullptr);
	Discord::DiscordClient::getInstance().setMessageDeleteCallback(nullptr);
	Discord::DiscordClient::getInstance().setMessageReactionAddCallback(nullptr);
	Discord::DiscordClient::getInstance().setMessageReactionRemoveCallback(nullptr);
	Discord::DiscordClient::getInstance().setPollVoteCallback(nullptr);
	Discord::DiscordClient::getInstance().setInteractionCallback(nullptr);
	Discord::DiscordClient::getInstance().setModalCallback(nullptr);
	Discord::DiscordClient::getInstance().setConnectionCallback(nullptr);

	embedHeightCache.clear();
	revealedSpoilers.clear();
	ImageManager::getInstance().clearRemote();
}

void MessageScreen::onEnter() {
	isLoading = true;
	newMessageCount = 0;
	viewingHistory = false;
	isFetchingNewer = false;
	isJumping = false;
	highlightedMessageId.clear();
	highlightTimer = 0;

	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	std::lock_guard<std::recursive_mutex> lock(client.getMutex());
	Discord::Channel channel = client.getChannel(channelId);
	this->channelType = channel.type;
	this->channelTopic = channel.topic;
	this->guildId = client.getGuildIdFromChannel(channelId);
	const Discord::Guild *guildInfo = client.getGuildPtr(guildId);
	this->rulesChannelId = guildInfo ? guildInfo->rules_channel_id : "";

	if (!this->guildId.empty() && this->guildId != "DM") {
		const auto &guilds = client.getGuilds();
		for (const auto &g : guilds) {
			if (g.id == this->guildId) {
				this->rulesChannelId = g.rules_channel_id;
				break;
			}
		}
	}

	this->channelName = MessageUtils::getChannelDisplayName(channel);

	float maxTitleRight = isCallableChannel() ? 278.0f : 310.0f;
	this->truncatedChannelName = getTruncatedRichText(this->channelName, maxTitleRight - 56.0f, 0.55f, 0.55f);

	client.setSelectedChannelId(channelId);

	if (!this->guildId.empty()) {
		client.sendLazyRequest(this->guildId, channelId);
	}

	if (channel.type == 1 && !channel.recipients.empty()) {
		const auto &r = channel.recipients[0];
		dmRecipientId = r.id;
		dmRecipientAvatar = r.avatar;
		dmRecipientDiscriminator = r.discriminator;
		Discord::AvatarCache::getInstance().prefetchAvatar(r.id, r.avatar, r.discriminator);
		client.fetchUserProfile(r.id);
	} else if (channel.type == 3 && !channel.icon.empty()) {
		groupIconHash = channel.icon;
		Discord::AvatarCache::getInstance().prefetchChannelIcon(channel.id, channel.icon);
	}
	canSendCached = client.canSendMessage(channelId);
	canSendRecheck = 0;

	client.setMessageCallback([this](const Discord::Message &msg) { onMessageCreate(msg); });
	client.setMessageUpdateCallback([this](const Discord::Message &msg) { onMessageUpdate(msg); });
	client.setMessageDeleteCallback([this](const std::string &msgId) { onMessageDelete(msgId); });

	client.setMessageReactionAddCallback([this](const std::string &channelId, const std::string &messageId,
	                                            const std::string &userId, const Discord::Emoji &emoji) {
		if (channelId == this->channelId) {
			onReaction(messageId, emoji, userId, true);
		}
	});

	client.setMessageReactionRemoveCallback([this](const std::string &channelId, const std::string &messageId,
	                                               const std::string &userId, const Discord::Emoji &emoji) {
		if (channelId == this->channelId) {
			onReaction(messageId, emoji, userId, false);
		}
	});

	client.setPollVoteCallback([this](const std::string &channelId, const std::string &messageId,
	                                  const std::string &userId, int answerId, bool added) {
		if (channelId != this->channelId) {
			return;
		}
		if (userId == Discord::DiscordClient::getInstance().getCurrentUser().id) {
			return;
		}
		std::lock_guard<std::recursive_mutex> lock(messageMutex);
		for (auto &msg : this->messages) {
			if (msg.id != messageId || !msg.hasPoll) {
				continue;
			}
			for (auto &answer : msg.poll.answers) {
				if (answer.id == answerId) {
					answer.count = std::max(0, answer.count + (added ? 1 : -1));
					break;
				}
			}
			break;
		}
	});

	client.setInteractionCallback(
	    [this](const std::string &nonce, Discord::InteractionResult result) { onInteractionResult(nonce, result); });
	client.setModalCallback([this](const Discord::Modal &m) { onModalCreate(m); });

	client.setConnectionCallback([this]() {
		Logger::log("[UI] Gateway reconnected, catching up messages...");
		catchUpMessages();
	});

	this->truncatedChannelName = getTruncatedRichText(this->channelName, 310.0f - 56.0f, 0.55f, 0.55f);
	this->messages = client.getEphemeralMessages(channelId);
	targetScrollY = 0.0f;
	currentScrollY = 0.0f;
	totalContentHeight = 0.0f;
	rebuildLayoutCache();
	isForumView = (channel.type == 15);
	// DMs carry no guild permissions, so the viewable flag never applies to them.
	bool isPrivate = (channel.type == 1 || channel.type == 3);
	isHiddenChannel = !isPrivate && !channel.viewable &&
	                  (guildId.empty() || !guildInfo || guildInfo->ownerId != client.getCurrentUser().id);

	if (isHiddenChannel) {
		isLoading = false;
	} else if (isForumView) {
		client.fetchForumThreads(channelId, [this, token = aliveToken](const std::vector<Discord::Channel> &threads) {
			if (!*token) {
				return;
			}
			std::vector<Discord::Message> threadMsgs;
			for (const auto &t : threads) {
				Discord::Message m;
				m.id = t.id;
				m.content = t.name;
				m.displayContent = t.name;
				m.author.username = TR("message.thread");
				m.type = t.type;
				m.timestamp = "";
				threadMsgs.push_back(m);
			}
			{
				std::lock_guard<std::recursive_mutex> lock(messageMutex);
				if (!*token) {
					return;
				}
				this->messages = threadMsgs;
				rebuildLayoutCache();
				if (!this->messages.empty()) {
					selectedIndex = 0;
				}
			}
			isLoading = false;
		});
	} else {
		client.fetchMessagesAsync(channelId, 50,
		                          [this, token = aliveToken](const std::vector<Discord::Message> &fetched) {
			                          if (!*token) {
				                          return;
			                          }
			                          {
				                          std::lock_guard<std::recursive_mutex> lock(messageMutex);
				                          if (!*token) {
					                          return;
				                          }
				                          replaceHistory(fetched);
				                          rebuildLayoutCache();
				                          scrollToBottom();
			                          }
			                          isLoading = false;
			                          Discord::DiscordClient::getInstance().markChannelReadLatest(
			                              this->channelId, fetched.empty() ? "" : fetched.front().id);
		                          });
	}

	if (!this->guildId.empty()) {
		client.sendLazyRequest(this->guildId, channelId);
	}
}

bool MessageScreen::isAnimating() const {
	if (bottomMode == BottomScreenMode::EMOJI_PICKER && emojiPicker && emojiPicker->isAnimating()) {
		return true;
	}
	if (VoiceControls::visible()) {
		return true;
	}
	if (highlightTimer > 0) {
		return true;
	}
	return currentScrollY != targetScrollY;
}

bool MessageScreen::hidesMenu() const { return bottomMode == BottomScreenMode::EMOJI_PICKER; }

void MessageScreen::flushMemberFetches() {
	if (queuedMemberFetches.empty()) {
		return;
	}

	if (guildId.empty() || guildId == "DM") {
		queuedMemberFetches.clear();
		return;
	}

	Discord::DiscordClient::getInstance().requestMembers(guildId, queuedMemberFetches);

	// The reply is a gateway event, not a per-request callback, so anything the
	// chunk leaves out is retried after this cooldown rather than never.
	uint64_t retryAt = osGetTime() + (30 * 1000);
	for (const auto &uid : queuedMemberFetches) {
		failedMemberFetches[uid] = retryAt;
		pendingMemberFetches.erase(uid);
	}
	queuedMemberFetches.clear();
}

void MessageScreen::update() {
	flushMemberFetches();

	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	std::unique_lock<std::recursive_mutex> clientLock(client.getMutex());
	std::unique_lock<std::recursive_mutex> updateLock(messageMutex);

	uint32_t currentGen = ImageManager::getInstance().getGeneration();
	if (currentGen != lastImageGeneration) {
		lastImageGeneration = currentGen;
		rebuildLayoutCache();
	}

	int64_t today = (MessageUtils::getUtcNow() + (time_t)MessageUtils::get3DSLocalTimeOffset()) / 86400;
	if (cacheDayStamp >= 0 && today != cacheDayStamp) {
		rebuildLayoutCache();
	}

	if (interactionPending && osGetTime() - interactionSentAt > INTERACTION_TIMEOUT_MS) {
		onInteractionResult(interactionNonce, Discord::InteractionResult::FAILURE);
	}
	if (!interactionToast.empty()) {
		ScreenManager::getInstance().showToast(Core::I18n::getInstance().get(interactionToast));
		interactionToast.clear();
	}
	if (highlightTimer > 0) {
		highlightTimer--;
		if (highlightTimer == 0) {
			highlightedMessageId.clear();
		}
	}

	u32 kDown = hidKeysDown();
	u32 kHeld = hidKeysHeld();
	u32 kUp = hidKeysUp();

	if (VoicePopup::getInstance().isOpen()) {
		if (VoicePopup::getInstance().handleKeys(kDown)) {
			return;
		}
		if ((kDown | kHeld) & KEY_TOUCH) {
			touchPosition touch;
			hidTouchRead(&touch);
			VoicePopup::getInstance().handleTouch(touch, (kDown & KEY_TOUCH) != 0, (kHeld & KEY_TOUCH) != 0);
			return;
		}
	}

	if (((kDown | kHeld) & KEY_TOUCH) && bottomMode != BottomScreenMode::EMOJI_PICKER) {
		touchPosition touch;
		hidTouchRead(&touch);

		if (kDown & KEY_TOUCH) {
			if (isMenuOpen) {
				isMenuOpen = false;
				menuDeleteConfirm = false;
				return;
			}
			isDraggingBottom = false;
			BottomLayout layout = computeBottomLayout(false);
			if (layout.showVoiceControls && VoiceControls::handleTouch(touch, layout.voiceX, layout.voiceY)) {
				return;
			}

			bool handled = false;
			if (!isMenuOpen && !isLoading) {
				auto isTouched = [&](float x, float y, float w, float h) {
					return touch.px >= x && touch.px <= x + w && touch.py >= y && touch.py <= y + h;
				};

				if (handleComposerTouch(touch, layout, false, clientLock, updateLock)) {
					return;
				} else if (layout.showScrollBtn &&
				           isTouched(layout.scrollX, layout.scrollY, layout.scrollSize, layout.scrollSize)) {
					if (viewingHistory) {
						jumpToLatest();
					} else {
						scrollToBottom();
					}
					handled = true;
				} else if (layout.showCallBtn &&
				           isTouched(layout.callX, layout.callY, layout.callSize, layout.callSize)) {
					startCall();
					handled = true;
				}
			}

			if (!handled) {
				std::vector<Discord::VoiceParticipant> participants = callParticipants();
				if (isCallActive() || !participants.empty()) {
					int maxRows = layout.showVoiceControls ? 3 : 4;
					if (VoiceControls::handleParticipantTouch(touch, 57.0f, participants, maxRows)) {
						handled = true;
					}
				}
			}

			if (!handled) {
				isDraggingBottom = true;
				lastTouch = touch;
			}
		} else if (isDraggingBottom) {
			float dy = touch.py - lastTouch.py;
			bottomScrollY -= dy;
			lastTouch = touch;
		}
	} else {
		isDraggingBottom = false;
	}

	if ((kDown & KEY_B) && !isMenuOpen && !picker.open && !modalOpen && linkPopupUrl.empty()) {
		if (bottomMode == BottomScreenMode::EMOJI_PICKER) {
			bottomMode = BottomScreenMode::TOPIC;
			return;
		}

		if (pollMode) {
			pollMode = false;
			return;
		}

		if (componentMode) {
			componentMode = false;
			return;
		}

		if (isReplying()) {
			clearReply();
			return;
		}

		// Leaving before the messages arrive still counts as having opened the channel.
		if (!isForumView && (isLoading || wasAtBottom)) {
			Discord::DiscordClient::getInstance().markChannelReadLatest(channelId, getLatestRealMessageId());
		}

		Discord::DiscordClient::getInstance().setMessageCallback(nullptr);
		Discord::DiscordClient::getInstance().setMessageUpdateCallback(nullptr);
		Discord::DiscordClient::getInstance().setMessageDeleteCallback(nullptr);
		Discord::DiscordClient::getInstance().setMessageReactionAddCallback(nullptr);
		Discord::DiscordClient::getInstance().setMessageReactionRemoveCallback(nullptr);
		Discord::DiscordClient::getInstance().setPollVoteCallback(nullptr);
		Discord::DiscordClient::getInstance().setInteractionCallback(nullptr);
		Discord::DiscordClient::getInstance().setModalCallback(nullptr);
		Discord::DiscordClient::getInstance().setConnectionCallback(nullptr);

		{
			std::lock_guard<std::recursive_mutex> lock(client.getMutex());
			Discord::Channel channel = client.getChannel(channelId);
			if (!channel.parent_id.empty()) {
				Discord::Channel parent = client.getChannel(channel.parent_id);
				if (parent.type == 15) {
					client.setSelectedChannelId(channel.parent_id);
				}
			}
		}

		ScreenManager::getInstance().returnToPreviousScreen();
		return;
	}

	if (isLoading) {
		return;
	}

	if (pollMode && (selectedIndex < 0 || selectedIndex >= (int)this->messages.size() ||
	                 !this->messages[selectedIndex].hasPoll || pollEnded(this->messages[selectedIndex].poll))) {
		pollMode = false;
	}

	if (componentMode) {
		const auto controls = selectedControls();
		if (componentIndex >= (int)controls.size() || !canUseControl(*controls[componentIndex])) {
			componentMode = false;
			if (!modalOpen) {
				picker.open = false;
			}
		}
	}

	if (!linkPopupUrl.empty()) {
		if (kDown & (KEY_A | KEY_B)) {
			linkPopupUrl.clear();
		}
		return;
	}

	if (picker.open) {
		updateSelectPicker(kDown, kHeld);
		return;
	}

	if (modalOpen) {
		updateModal(kDown, kHeld, updateLock);
		return;
	}

	if (isMenuOpen) {
		int itemCount = (int)menuOptions.size();
		circlePosition menuCircle;
		hidCircleRead(&menuCircle);
		bool downHeld = (kHeld & KEY_DOWN) || menuCircle.dy < -35;
		bool upHeld = (kHeld & KEY_UP) || menuCircle.dy > 35;

		if (kDown & (KEY_DOWN | KEY_UP)) {
			menuRepeatTimer = 22;
		} else if (!downHeld && !upHeld) {
			menuRepeatTimer = 0;
		}

		int prevIndex = menuIndex;
		if (itemCount > 0) {
			if (kDown & KEY_DOWN) {
				menuIndex = (menuIndex + 1) % itemCount;
			} else if (kDown & KEY_UP) {
				menuIndex = (menuIndex + itemCount - 1) % itemCount;
			} else if (downHeld && (--menuRepeatTimer <= 0)) {
				if (menuIndex < itemCount - 1) {
					menuIndex++;
				}
				menuRepeatTimer = 6;
			} else if (upHeld && (--menuRepeatTimer <= 0)) {
				if (menuIndex > 0) {
					menuIndex--;
				}
				menuRepeatTimer = 6;
			}
		}
		if (menuIndex != prevIndex) {
			menuDeleteConfirm = false;
		}

		if (kDown & KEY_X) {
			isMenuOpen = false;
			menuDeleteConfirm = false;
			return;
		}

		if (kDown & KEY_B) {
			if (menuDeleteConfirm) {
				menuDeleteConfirm = false;
			} else {
				isMenuOpen = false;
			}
			return;
		}

		if (kDown & KEY_A) {
			if (menuIndex < 0 || menuIndex >= (int)menuActions.size()) {
				isMenuOpen = false;
				menuDeleteConfirm = false;
				return;
			}

			std::string action = menuActions[menuIndex];
			if (action == "Delete" && !menuDeleteConfirm) {
				menuDeleteConfirm = true;
				return;
			}
			menuDeleteConfirm = false;
			isMenuOpen = false;

			if (action == "ToggleSpoiler") {
				if (selectedIndex >= 0 && selectedIndex < (int)messages.size()) {
					const std::string &id = messages[selectedIndex].id;
					if (!revealedSpoilers.erase(id)) {
						revealedSpoilers.insert(id);
					}
				}
			} else if (action == "React") {
				openEmojiPicker(EmojiPicker::Mode::REACTION);
			} else if (action == "Reply") {
				if (selectedIndex >= 0 && selectedIndex < (int)messages.size()) {
					replyingToMessageId = messages[selectedIndex].id;
					replyingToAuthorName = messages[selectedIndex].author.global_name.empty()
					                           ? messages[selectedIndex].author.username
					                           : messages[selectedIndex].author.global_name;
				}
			} else if (action == "JumpToReply") {
				if (selectedIndex >= 0 && selectedIndex < (int)messages.size()) {
					std::string targetId = messages[selectedIndex].referencedMessageId;
					jumpToMessage(targetId);
				}
			} else if (action == "Edit") {
				if (selectedIndex >= 0 && selectedIndex < (int)messages.size()) {
					std::string editId = messages[selectedIndex].id;
					std::string oldContent = messages[selectedIndex].content;

					updateLock.unlock();
					auto res = runKeyboard(TR("common.message_hint"), oldContent);
					updateLock.lock();

					if (res.button == SWKBD_BUTTON_RIGHT && !res.text.empty() && res.text != oldContent) {
						Discord::DiscordClient::getInstance().editMessage(channelId, editId, res.text);
						for (auto &msg : messages) {
							if (msg.id == editId) {
								msg.content = res.text;
								msg.displayContent = UI::MessageUtils::buildDisplayContent(msg);
								break;
							}
						}
						rebuildLayoutCache();
					}
				}
			} else if (action == "Delete") {
				if (selectedIndex >= 0 && selectedIndex < (int)messages.size()) {
					std::string mid = this->messages[selectedIndex].id;
					if (Discord::DiscordClient::getInstance().deleteMessage(channelId, mid)) {
						removeSelectedMessage();
					}
				}
			} else if (action == "Dismiss") {
				if (selectedIndex >= 0 && selectedIndex < (int)messages.size()) {
					Discord::DiscordClient::getInstance().forgetEphemeralMessage(channelId,
					                                                             this->messages[selectedIndex].id);
					removeSelectedMessage();
				}
			} else if (action == "Retry") {
				if (selectedIndex >= 0 && selectedIndex < (int)messages.size()) {
					const auto &msg = messages[selectedIndex];
					for (const auto &attach : msg.attachments) {
						std::string url = attach.proxy_url.empty() ? attach.url : attach.proxy_url;
						ImageManager::getInstance().clearFailed(url);
						ImageManager::getInstance().prefetch(url, attach.width, attach.height);
					}
					for (const auto &sticker : msg.stickers) {
						ImageManager::getInstance().clearFailed(stickerUrl(sticker));
						prefetchSticker(sticker, Network::RequestPriority::BACKGROUND);
					}
					for (const auto &embed : msg.embeds) {
						if (!embed.gif_url.empty()) {
							ImageManager::getInstance().clearFailed(embed.gif_url);
						}
						if (!embed.image_url.empty()) {
							ImageManager::getInstance().clearFailed(embed.image_url);
							if (!embed.image_proxy_url.empty()) {
								ImageManager::getInstance().clearFailed(embed.image_proxy_url);
							}
							std::string mainUrl =
							    embed.image_proxy_url.empty() ? embed.image_url : embed.image_proxy_url;
							ImageManager::getInstance().prefetch(mainUrl, embed.image_width, embed.image_height);
						}
						if (!embed.thumbnail_url.empty()) {
							ImageManager::getInstance().clearFailed(embed.thumbnail_url);
							if (!embed.thumbnail_proxy_url.empty()) {
								ImageManager::getInstance().clearFailed(embed.thumbnail_proxy_url);
							}
							std::string thumbUrl =
							    embed.thumbnail_proxy_url.empty() ? embed.thumbnail_url : embed.thumbnail_proxy_url;
							ImageManager::getInstance().prefetch(thumbUrl, embed.thumbnail_width,
							                                     embed.thumbnail_height);
						}
					}
				}
			}
		}
		return;
	}

	bool shouldMoveDown = false;
	bool shouldMoveUp = false;
	bool isManualScrolling = false;

	circlePosition circle;
	hidCircleRead(&circle);
	bool isAnalogMoving = abs(circle.dx) > 35 || abs(circle.dy) > 35;

	if (abs(circle.dy) > 35 && bottomMode != BottomScreenMode::EMOJI_PICKER) {
		float scrollDelta = circle.dy * 0.08f;
		targetScrollY -= scrollDelta;
		const float SCREEN_HEIGHT = 240.0f;
		float maxScroll = std::max(0.0f, totalContentHeight - SCREEN_HEIGHT);
		targetScrollY = std::clamp(targetScrollY, 0.0f, maxScroll);
		isManualScrolling = true;
	} else {
		isManualScrolling = false;
	}

	if (componentMode && componentCursorHeight > 0.0f) {
		const float topLimit = 28.0f;
		const float bottomLimit = 232.0f;
		const float cursorTop = componentCursorTop - targetScrollY;
		if (cursorTop < topLimit) {
			targetScrollY = componentCursorTop - topLimit;
		} else if (cursorTop + componentCursorHeight > bottomLimit) {
			targetScrollY = componentCursorTop + componentCursorHeight - bottomLimit;
		}
		targetScrollY = std::clamp(targetScrollY, 0.0f, std::max(0.0f, totalContentHeight - 240.0f));
	}

	float scrollSpeed = 0.5f;
	currentScrollY += (targetScrollY - currentScrollY) * scrollSpeed;
	if (std::fabs(targetScrollY - currentScrollY) < 0.5f) {
		currentScrollY = targetScrollY;
	}

	if (bottomMode == BottomScreenMode::EMOJI_PICKER) {
		if (emojiPicker->getMode() == EmojiPicker::Mode::INPUT && (kDown & KEY_TOUCH)) {
			touchPosition touch;
			hidTouchRead(&touch);
			if (touch.py >= 198) {
				BottomLayout layout = computeBottomLayout(false, true);
				if (handleComposerTouch(touch, layout, true, clientLock, updateLock)) {
					return;
				}
			}
		}
		int oldCat = emojiPicker->getCurrentCategory();
		emojiPicker->update(kDown, kHeld, kUp, circle);
		if (oldCat != emojiPicker->getCurrentCategory()) {
			EmojiManager::getInstance().onCategoryChanged(getVisibleTwemojis());
		}
	} else {
		if (!isAnalogMoving) {
			if (kDown & KEY_DOWN) {
				shouldMoveDown = true;
				keyRepeatTimer = 0;
			} else if (kHeld & KEY_DOWN) {
				keyRepeatTimer++;
				if (keyRepeatTimer >= REPEAT_INITIAL_DELAY) {
					if ((keyRepeatTimer - REPEAT_INITIAL_DELAY) % REPEAT_INTERVAL == 0) {
						shouldMoveDown = true;
					}
				}
			}

			if (kDown & KEY_UP) {
				shouldMoveUp = true;
				keyRepeatTimer = 0;
			} else if (kHeld & KEY_UP) {
				keyRepeatTimer++;
				if (keyRepeatTimer >= REPEAT_INITIAL_DELAY) {
					if ((keyRepeatTimer - REPEAT_INITIAL_DELAY) % REPEAT_INTERVAL == 0) {
						shouldMoveUp = true;
					}
				}
			}

			if (!(kHeld & (KEY_UP | KEY_DOWN))) {
				keyRepeatTimer = 0;
			}
		} else {
			keyRepeatTimer = 0;
		}

		if (pollMode && (shouldMoveDown || shouldMoveUp)) {
			int answerCount = 0;
			if (selectedIndex >= 0 && selectedIndex < (int)this->messages.size()) {
				answerCount = (int)this->messages[selectedIndex].poll.answers.size();
			}
			if (answerCount > 0) {
				pollAnswerIndex += shouldMoveDown ? 1 : -1;
				pollAnswerIndex = std::clamp(pollAnswerIndex, 0, answerCount - 1);
			}
			shouldMoveDown = false;
			shouldMoveUp = false;
		}

		if (componentMode) {
			if (shouldMoveDown || (kDown & KEY_RIGHT)) {
				moveComponentCursor(1);
			} else if (shouldMoveUp || (kDown & KEY_LEFT)) {
				moveComponentCursor(-1);
			}
			shouldMoveDown = false;
			shouldMoveUp = false;
		}

		if (!isManualScrolling && (shouldMoveDown || shouldMoveUp)) {
			if (shouldMoveDown) {
				bool visible = false;
				if (selectedIndex >= 0 && selectedIndex < (int)messagePositions.size()) {
					float y = messagePositions[selectedIndex];
					float h = messageHeights[selectedIndex];
					visible = (y + h > currentScrollY && y < currentScrollY + 240.0f);
				}

				if (!visible && !messagePositions.empty()) {
					auto it = std::lower_bound(messagePositions.begin(), messagePositions.end(), currentScrollY);
					int snapIdx = std::distance(messagePositions.begin(), it);
					if (snapIdx > 0 && (messagePositions[snapIdx - 1] + messageHeights[snapIdx - 1] > currentScrollY)) {
						snapIdx--;
					}
					if (snapIdx >= (int)this->messages.size()) {
						snapIdx = (int)this->messages.size() - 1;
					}
					selectedIndex = snapIdx;
				} else if (selectedIndex < (int)this->messages.size() - 1) {
					selectedIndex++;
					ensureSelectionVisible();
				}
			} else if (shouldMoveUp) {
				bool visible = false;
				if (selectedIndex >= 0 && selectedIndex < (int)messagePositions.size()) {
					float y = messagePositions[selectedIndex];
					float h = messageHeights[selectedIndex];
					visible = (y + h > currentScrollY && y < currentScrollY + 240.0f);
				}

				if (!visible && !messagePositions.empty()) {
					auto it =
					    std::lower_bound(messagePositions.begin(), messagePositions.end(), currentScrollY + 240.0f);
					int snapIdx = std::distance(messagePositions.begin(), it);
					if (snapIdx > 0) {
						snapIdx--;
					}
					if (snapIdx >= (int)this->messages.size()) {
						snapIdx = (int)this->messages.size() - 1;
					}
					selectedIndex = snapIdx;
				} else if (selectedIndex > 0) {
					selectedIndex--;
					ensureSelectionVisible();
				}
			}
		}

		if (kDown & KEY_A) {
			if (selectedIndex >= 0 && selectedIndex < (int)this->messages.size()) {
				const auto &msg = this->messages[selectedIndex];
				if (isForumView) {
					Discord::DiscordClient::getInstance().setSelectedChannelId(msg.id);
					ScreenManager::getInstance().setScreen(ScreenType::MESSAGES);
					return;
				} else if (pollMode) {
					submitPollVote(pollAnswerIndex);
					return;
				} else if (componentMode) {
					activateControl();
					return;
				} else if (msg.hasPoll && !msg.poll.answers.empty() && !pollEnded(msg.poll)) {
					pollMode = true;
					pollAnswerIndex = 0;
					return;
				} else if (enterComponentMode()) {
					return;
				} else {
					if (!selectedIsEphemeral()) {
						openEmojiPicker(EmojiPicker::Mode::REACTION);
					}
					return;
				}
			}
		}

		if ((kDown & KEY_X) && !(kHeld & KEY_SELECT) && !this->messages.empty()) {
			if (selectedIndex >= 0 && selectedIndex < (int)this->messages.size()) {
				showMessageOptions();
			}
		}
	}

	if (showNewMessageIndicator) {
		const float SCREEN_HEIGHT = 240.0f;
		float maxScroll = std::max(0.0f, totalContentHeight - SCREEN_HEIGHT);
		if (currentScrollY >= maxScroll - 5.0f) {
			showNewMessageIndicator = false;
			newMessageCount = 0;
		}
	}

	if (currentScrollY < 40.0f && !isFetchingHistory && !isJumping && hasMoreHistory && !this->messages.empty()) {
		isFetchingHistory = true;
		fetchOlderMessages();
	}

	if (viewingHistory && !isFetchingNewer && !isJumping && !this->messages.empty()) {
		float maxScroll = std::max(0.0f, totalContentHeight - 240.0f);
		if (currentScrollY > maxScroll - 40.0f) {
			isFetchingNewer = true;
			fetchNewerMessages();
		}
	}

	if (!isLoading && !isForumView && !messages.empty()) {
		const float SCREEN_HEIGHT = 240.0f;
		float maxScroll = std::max(0.0f, totalContentHeight - SCREEN_HEIGHT);
		bool atBottom = (targetScrollY >= maxScroll - 5.0f);
		if (atBottom && !viewingHistory) {
			checkAndMarkChannelRead();
		}
		wasAtBottom = atBottom;
	}
}

static bool editedFitsOnLastLine(const UI::MarkdownRenderer::Layout &layout, float maxWidth) {
	if (layout.lastLineType == Utils::Markdown::BlockType::CODE_BLOCK) {
		return false;
	}
	float editedWidth = UI::measureText(TR("message.edited"), 0.35f, 0.35f);
	return layout.lastLineEndX + 4.0f + editedWidth <= maxWidth;
}

float MessageScreen::calculateMessageHeight(const Discord::Message &msg, bool showHeader) {
	float topMargin = showHeader ? 4.0f : 0.0f;
	float totalH = 0.0f;
	float maxWidth = 400.0f;

	if (isForumView) {
		return 45.0f;
	}

	if (!msg.showsContent()) {
		totalH = 22.0f;
		if (msg.hasPollResult) {
			totalH += 26.0f;
		}
	} else {
		if (msg.showsReplyPreview() || msg.showsCommandLine()) {
			totalH += 12.0f;
		}

		if (msg.isForwarded) {
			totalH += 15.0f;
		}

		if (showHeader) {
			totalH += 14.0f;
		}

		std::string content = msg.displayContent;
		if (!content.empty()) {
			int emojiCount = 0;
			if (MessageUtils::isEmojiOnly(content, emojiCount) && emojiCount <= 10) {
				float lineHeight = (emojiCount <= 3) ? 34.0f : 26.0f;
				totalH += lineHeight;
			} else {
				auto layout = UI::MarkdownRenderer::get(content, 350.0f, 0.4f);
				totalH += layout->height;

				if (!msg.edited_timestamp.empty() && !editedFitsOnLastLine(*layout, 350.0f)) {
					totalH += 12.0f;
				}
			}
		}

		if (msg.hasPoll) {
			totalH += calculatePollHeight(msg.poll, 400.0f - 42.0f - 10.0f) + 6.0f;
		}

		if (!msg.embeds.empty()) {
			float embedMaxWidth = 400.0f - 42.0f - 10.0f;
			for (const auto &embed : msg.embeds) {
				totalH += calculateEmbedHeight(embed, embedMaxWidth) + 6.0f;
			}
		}

		if (!msg.isComponentsV2()) {
			for (const auto &attach : msg.attachments) {
				totalH += attachmentHeight(attach, maxWidth - 42.0f - 10.0f);
			}
		}

		totalH += msg.stickers.size() * (STICKER_SIZE + 4.0f);

		if (!msg.blocks.empty()) {
			BlockPass pass{msg};
			totalH += layoutBlocks(msg.blocks, 0.0f, 0.0f, BLOCK_WIDTH, pass) + 4.0f;
		}

		if (msg.isEphemeral()) {
			totalH += EPHEMERAL_NOTE_H;
		}
	}

	if (!msg.reactions.empty()) {
		float textOffsetX = 42.0f;
		float reactionX = textOffsetX;
		float rowHeight = 21.0f;
		float gap = 4.0f;
		float wrapBound = 320.0f;
		float currentReactionsH = rowHeight;

		for (const auto &react : msg.reactions) {
			std::string countStr = std::to_string(react.count);
			float countW = UI::measureText(countStr, 0.4f, 0.4f);
			float emojiW = 18.0f;
			float boxPad = 6.0f;
			float boxW = emojiW + countW + boxPad + 4.0f;

			if (reactionX + boxW > textOffsetX + wrapBound) {
				reactionX = textOffsetX;
				currentReactionsH += rowHeight + gap;
			}
			reactionX += boxW + gap;
		}
		totalH += currentReactionsH + 7.0f;
	}

	if (showHeader && msg.showsContent()) {
		if (totalH < 28.0f) {
			totalH = 28.0f;
		}
	}

	return topMargin + totalH + 3.0f;
}

float MessageScreen::drawForumMessage(const Discord::Message &msg, float y, bool isSelected) {
	float drawY = y + 2.0f;
	float cardH = 40.0f;

	u32 bgColor = isSelected ? ScreenManager::colorBackgroundLight() : ScreenManager::colorBackgroundDark();
	if (isSelected) {
		C2D_DrawRectSolid(0.0f, drawY, 0.5f, 400.0f, cardH, bgColor);
		C2D_DrawRectSolid(0.0f, drawY, 0.5f, 4.0f, cardH, ScreenManager::colorAccent());
		C2D_DrawRectSolid(10.0f, drawY + cardH - 1.0f, 0.5f, 380.0f, 1.0f, C2D_Color32(60, 60, 70, 255));
	}

	std::string icon = "#";
	if (msg.type == 10) {
		icon = "!";
	} else if (msg.type == 12) {
		icon = "@";
	}

	drawText(15.0f, drawY + 10.0f, 0.5f, 0.6f, 0.6f, ScreenManager::colorTextMuted(), icon);

	std::string name = getTruncatedText(msg.content, 400.0f - 40.0f - 15.0f, 0.5f, 0.5f);
	drawText(40.0f, drawY + 8.0f, 0.5f, 0.5f, 0.5f, ScreenManager::colorText(), name);

	return 45.0f;
}

namespace {
bool drawEmojiGlyph(const Discord::Emoji &emoji, float x, float y, float box, float z);
}

float MessageScreen::drawSystemMessage(const Discord::Message &msg, float y, float topMargin, float height,
                                       bool isSelected) {
	float blockHeight = 14.0f;
	float drawY = y + topMargin + ((height - topMargin - blockHeight) / 2.0f);
	if (msg.hasPollResult || !msg.reactions.empty()) {
		drawY = y + topMargin + 4.0f;
	}

	u32 iconColor = ScreenManager::colorSuccess();
	std::string icon = "->";
	std::string text = "";
	std::string authorName = msg.author.global_name.empty() ? msg.author.username : msg.author.global_name;

	u32 nameColor = authorNameColor(msg);

	if (msg.type == 7 || msg.type == 1) {
		std::string targetName = "";
		if (msg.type == 1 && !msg.mentions.empty()) {
			targetName = msg.mentions[0].global_name.empty() ? msg.mentions[0].username : msg.mentions[0].global_name;
		}
		text = (msg.type == 7) ? TR("message.system.joined")
		                       : Core::I18n::format(TR("message.system.recipient_add"), targetName);
		iconColor = C2D_Color32(55, 151, 93, 255);
	} else if (msg.type == 2) {
		std::string targetName = "";
		if (!msg.mentions.empty()) {
			targetName = msg.mentions[0].global_name.empty() ? msg.mentions[0].username : msg.mentions[0].global_name;
		}
		text = Core::I18n::format(TR("message.system.recipient_remove"), targetName);
		iconColor = C2D_Color32(237, 66, 69, 255);
	} else if (msg.type >= 8 && msg.type <= 11) {
		text = TR("message.system.boosted");
		iconColor = C2D_Color32(253, 112, 243, 255);
	} else if (msg.type == 6) {
		iconColor = ScreenManager::colorTextMuted();
		text = TR("message.system.pinned");
	} else if (msg.type == 4) {
		iconColor = ScreenManager::colorTextMuted();
		text = Core::I18n::format(TR("message.system.name_changed"), msg.content);
	} else if (msg.type == 5) {
		iconColor = ScreenManager::colorTextMuted();
		text = TR("message.system.icon_changed");
	} else if (msg.type == 3) {
		iconColor = C2D_Color32(55, 151, 93, 255);
		text = TR("message.system.call");
	} else if (msg.type == 46) {
		iconColor = ScreenManager::colorTextMuted();
		text = Core::I18n::format(TR("message.system.poll_ended"), msg.pollResult.question);
	} else {
		return height;
	}

	if (true) {
		std::string iconPath;
		if (msg.type == 6) {
			iconPath = "romfs:/discord-icons/pin.png";
		} else if (msg.type == 4 || msg.type == 5) {
			iconPath = "romfs:/discord-icons/pencil.png";
		} else if (msg.type == 7 || msg.type == 1) {
			iconPath = "romfs:/discord-icons/arrow-right.png";
		} else if (msg.type == 2) {
			iconPath = "romfs:/discord-icons/arrow-left.png";
		} else if (msg.type >= 8 && msg.type <= 11) {
			iconPath = "romfs:/discord-icons/boostgem.png";
		} else if (msg.type == 3) {
			iconPath = "romfs:/discord-icons/phone.png";
		} else if (msg.type == 46) {
			iconPath = "romfs:/discord-icons/polls.png";
		} else {
			iconPath = "romfs:/discord-icons/chat.png";
		}

		if (authorName.empty()) {
			authorName = "Discord";
		}

		C3D_Tex *tex = ImageManager::getInstance().getLocalImage(iconPath, true);
		if (tex) {
			float iconSize = 14.0f;
			Tex3DS_SubTexture subtex = {(u16)tex->width, (u16)tex->height, 0.0f, 1.0f, 1.0f, 0.0f};
			C2D_Image img = {tex, &subtex};
			C2D_ImageTint tint;
			C2D_PlainImageTint(&tint, iconColor, 1.0f);

			float scaleX = iconSize / tex->width;
			float scaleY = iconSize / tex->height;

			C2D_DrawImageAt(img, 17.0f, drawY, 0.5f, &tint, scaleX, scaleY);
		} else {
			drawText(12.0f, drawY, 0.55f, 0.35f, 0.35f, iconColor, "->");
		}
	}

	const float textOffsetX = 42.0f;
	float currentX = textOffsetX;
	drawRichText(currentX, drawY, 0.5f, 0.42f, 0.42f, nameColor, authorName);
	currentX += UI::measureRichText(authorName, 0.42f, 0.42f);

	if (msg.type == 1 || msg.type == 2) {
		std::string templateStr =
		    TR(msg.type == 1 ? "message.system.recipient_add" : "message.system.recipient_remove");
		std::string targetName = "";
		if (!msg.mentions.empty()) {
			targetName = msg.mentions[0].global_name.empty() ? msg.mentions[0].username : msg.mentions[0].global_name;
		}

		size_t pos = templateStr.find("{0}");
		if (pos != std::string::npos) {
			std::string before = templateStr.substr(0, pos);
			std::string after = templateStr.substr(pos + 3);

			if (!before.empty()) {
				drawRichText(currentX, drawY, 0.5f, 0.42f, 0.42f, ScreenManager::colorTextMuted(), before);
				currentX += UI::measureRichText(before, 0.42f, 0.42f);
			}

			drawRichText(currentX, drawY, 0.5f, 0.42f, 0.42f, nameColor, targetName);
			currentX += UI::measureRichText(targetName, 0.42f, 0.42f);

			if (!after.empty()) {
				drawRichText(currentX, drawY, 0.5f, 0.42f, 0.42f, ScreenManager::colorTextMuted(), after);
			}
		} else {
			drawRichText(currentX, drawY, 0.5f, 0.42f, 0.42f, ScreenManager::colorTextMuted(), text);
		}
	} else {
		drawRichText(currentX, drawY, 0.5f, 0.42f, 0.42f, ScreenManager::colorTextMuted(), text);
	}

	if (msg.hasPollResult) {
		const Discord::PollResult &pr = msg.pollResult;
		float cardX = textOffsetX;
		float cardY = drawY + 16.0f;
		u32 cardColor = isSelected ? ScreenManager::colorBackgroundDark() : ScreenManager::colorBackgroundLight();
		drawRoundedRect(cardX, cardY, 0.44f, 300.0f, 28.0f, 5.0f, cardColor);

		float labelX = cardX + 8.0f;
		int pct = pr.totalVotes > 0 ? (pr.winnerVotes * 100 / pr.totalVotes) : 0;
		if (pr.hasWinner) {
			if ((!pr.winnerEmoji.id.empty() || !pr.winnerEmoji.name.empty()) &&
			    drawEmojiGlyph(pr.winnerEmoji, labelX, cardY + 4.0f, 16.0f, 0.46f)) {
				labelX += 20.0f;
			}
			drawText(labelX, cardY + 3.0f, 0.46f, 0.42f, 0.42f, ScreenManager::colorText(), pr.winnerText);
			std::string sub = TR("poll.winning_answer") + " ・ " + std::to_string(pct) + "%";
			drawText(cardX + 8.0f, cardY + 15.0f, 0.46f, 0.33f, 0.33f, ScreenManager::colorTextMuted(), sub);
		} else if (pr.totalVotes > 0) {
			drawText(labelX, cardY + 3.0f, 0.46f, 0.42f, 0.42f, ScreenManager::colorText(), TR("poll.tie"));
			drawText(cardX + 8.0f, cardY + 15.0f, 0.46f, 0.33f, 0.33f, ScreenManager::colorTextMuted(),
			         std::to_string(pct) + "%");
		} else {
			drawText(labelX, cardY + 8.0f, 0.46f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), TR("poll.no_winner"));
		}
	}

	return height;
}

float MessageScreen::drawReplyPreview(const Discord::Message &msg, float x, float y) {
	if (!msg.showsReplyPreview()) {
		return y;
	}

	std::string author =
	    !msg.referencedAuthorNickname.empty() ? msg.referencedAuthorNickname : msg.referencedAuthorName;
	std::string colon = ": ";

	float prefixW = 12.0f;
	float authorW = UI::measureRichText(author, 0.35f, 0.35f);
	float colonW = UI::measureRichText(colon, 0.35f, 0.35f);

	float maxWidthRef = 310.0f - x - (prefixW + authorW + colonW);

	std::string cleanedContent = Utils::Markdown::stripFormatting(msg.referencedContent);
	std::replace(cleanedContent.begin(), cleanedContent.end(), '\n', ' ');
	std::replace(cleanedContent.begin(), cleanedContent.end(), '\r', ' ');

	auto lines = MessageUtils::wrapText(cleanedContent, maxWidthRef, 0.35f);
	std::string replyContent = "";
	if (!lines.empty()) {
		replyContent = lines[0];
		if (lines.size() > 1) {
			replyContent += "...";
		}
	}

	float curX = x;

	drawReplyArrow(curX, y);
	curX += prefixW;

	u32 authorColor = ScreenManager::colorTextMuted();
	if (msg.referencedAuthorColor != 0) {
		authorColor = C2D_Color32((msg.referencedAuthorColor >> 16) & 0xFF, (msg.referencedAuthorColor >> 8) & 0xFF,
		                          msg.referencedAuthorColor & 0xFF, 255);
	}

	drawRichText(curX, y, 0.5f, 0.35f, 0.35f, authorColor, author);
	curX += authorW;
	drawRichText(curX, y, 0.5f, 0.35f, 0.35f, ScreenManager::colorTextMuted(), colon);
	curX += colonW;

	drawRichText(curX, y, 0.5f, 0.35f, 0.35f, ScreenManager::colorTextMuted(), replyContent);
	return y + 12.0f;
}

float MessageScreen::drawCommandLine(const Discord::Message &msg, float x, float y) {
	if (!msg.showsCommandLine()) {
		return y;
	}

	const float prefixW = 12.0f;
	const std::string text = Core::I18n::format(TR("message.used_command"), msg.interactionUser, msg.interactionName);
	drawReplyArrow(x, y);
	drawRichText(x + prefixW, y, 0.5f, 0.35f, 0.35f, ScreenManager::colorTextMuted(),
	             getTruncatedRichText(text, 310.0f - x - prefixW, 0.35f, 0.35f));
	return y + 12.0f;
}

float MessageScreen::drawForwardHeader(const Discord::Message &msg, float x, float y) {
	if (!msg.isForwarded) {
		return y;
	}

	std::string iconPath = "romfs:/discord-icons/arrow-angle-right-up.png";
	C3D_Tex *icon = UI::ImageManager::getInstance().getLocalImage(iconPath, true);
	if (icon) {
		float iconSize = 10.0f;
		Tex3DS_SubTexture subtex = {(u16)icon->width, (u16)icon->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image img = {icon, &subtex};

		C2D_ImageTint tint;
		C2D_PlainImageTint(&tint, ScreenManager::colorTextMuted(), 1.0f);

		C2D_DrawImageAt(img, x + 2.0f, y + 2.0f, 0.5f, &tint, iconSize / icon->width, iconSize / icon->height);

		drawText(x + iconSize + 6.0f, y, 0.5f, 0.38f, 0.38f, ScreenManager::colorTextMuted(), TR("message.forwarded"));
	} else {
		drawText(x + 2.0f, y, 0.5f, 0.38f, 0.38f, ScreenManager::colorTextMuted(), "-> " + TR("message.forwarded"));
	}

	return y + 15.0f;
}

u32 MessageScreen::authorNameColor(const Discord::Message &msg) {
	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();

	int roleColor = 0;
	if (!msg.member.role_ids.empty()) {
		roleColor = client.getRoleColor(guildId, msg.member);
	}

	if (roleColor == 0) {
		roleColor = client.getRoleColor(guildId, msg.author.id);
		if (roleColor == 0 && !guildId.empty()) {
			Discord::Member cached = client.getMember(guildId, msg.author.id);
			if (cached.user_id.empty()) {
				uint64_t now = osGetTime();
				auto it = failedMemberFetches.find(msg.author.id);
				bool onCooldown = (it != failedMemberFetches.end() && now < it->second);

				if (!onCooldown && pendingMemberFetches.find(msg.author.id) == pendingMemberFetches.end()) {
					pendingMemberFetches.insert(msg.author.id);
					queuedMemberFetches.push_back(msg.author.id);
				}
			}
		}
	}

	if (roleColor == 0) {
		return ScreenManager::colorText();
	}
	return C2D_Color32((roleColor >> 16) & 0xFF, (roleColor >> 8) & 0xFF, roleColor & 0xFF, 255);
}

float MessageScreen::drawAuthorHeader(const Discord::Message &msg, float x, float y, bool showHeader,
                                      const MessageRenderCache *renderCache) {
	if (!showHeader) {
		return y;
	}

	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();

	std::string displayName;
	if (!msg.member.nickname.empty()) {
		displayName = msg.member.nickname;
	} else {
		displayName = client.getMemberDisplayName(guildId, msg.author.id, msg.author);
	}

	u32 nameColor = authorNameColor(msg);

	float avatarX = 10.0f;
	float avatarSize = 28.0f;

	C3D_Tex *avatarTex =
	    Discord::AvatarCache::getInstance().getAvatar(msg.author.id, msg.author.avatar, msg.author.discriminator);
	if (avatarTex) {
		Tex3DS_SubTexture subtex = {(u16)avatarTex->width, (u16)avatarTex->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image img = {avatarTex, &subtex};
		C2D_DrawImageAt(img, avatarX, y, 0.5f, nullptr, avatarSize / avatarTex->width, avatarSize / avatarTex->height);
	} else {
		Discord::AvatarCache::getInstance().prefetchAvatar(msg.author.id, msg.author.avatar, msg.author.discriminator);

		C2D_DrawRectSolid(avatarX, y, 0.5f, avatarSize, avatarSize, C2D_Color32(80, 80, 100, 255));
		std::string initial = Utils::Utf8::getFirstChar(displayName.empty() ? "?" : displayName);
		drawText(avatarX + 10, y + 8, 0.6f, 0.45f, 0.45f, C2D_Color32(255, 255, 255, 255), initial);
	}

	drawRichText(x, y - 2.0f, 0.5f, 0.45f, 0.45f, nameColor, displayName);
	float nameWidth = UI::measureRichText(displayName, 0.45f, 0.45f);
	float timeX = x + nameWidth + 8.0f;
	std::string time = renderCache ? renderCache->headerTimestamp : MessageUtils::formatTimestamp(msg.timestamp);

	drawText(timeX, y, 0.5f, 0.35f, 0.35f, ScreenManager::colorTextMuted(), time);
	return y + 14.0f;
}

float MessageScreen::drawMessageContent(const Discord::Message &msg, float x, float y,
                                        const MessageRenderCache *renderCache) {
	std::string content = msg.displayContent;
	if (content.empty()) {
		return y;
	}

	int emojiCount = 0;
	float newY = y;
	float lastLineEndX = -1.0f;
	float lastLineHeight = 12.0f;
	bool appendEdited = false;

	bool isEmojiOnly = renderCache ? renderCache->isEmojiOnly : MessageUtils::isEmojiOnly(content, emojiCount);
	if (renderCache) {
		emojiCount = renderCache->emojiCount;
	}

	if (isEmojiOnly && emojiCount <= 10) {
		float jumboScale = (emojiCount <= 3) ? 1.15f : 0.85f;
		float lineHeight = (emojiCount <= 3) ? 34.0f : 26.0f;
		drawRichText(x, newY, 0.5f, jumboScale, jumboScale, ScreenManager::colorText(), content);
		newY += lineHeight;
	} else if (!content.empty()) {
		UI::MarkdownRenderer::LayoutRef layoutRef = (renderCache && renderCache->contentLayout)
		                                                ? renderCache->contentLayout
		                                                : UI::MarkdownRenderer::get(content, 350.0f, 0.4f);
		const auto &layout = *layoutRef;
		bool reveal = revealedSpoilers.count(msg.id) > 0;
		UI::MarkdownRenderer::draw(layout, x, newY, 0.5f, ScreenManager::colorText(), (size_t)-1, reveal);
		newY += layout.height;
		lastLineEndX = layout.lastLineEndX;
		lastLineHeight = layout.lastLineHeight;
		appendEdited = editedFitsOnLastLine(layout, 350.0f);
	}

	if (!msg.edited_timestamp.empty()) {
		std::string editedText = TR("message.edited");
		float editedScale = 0.35f;
		float padding = 4.0f;

		if (appendEdited) {
			drawText(x + lastLineEndX + padding, newY - lastLineHeight + 2.0f, 0.5f, editedScale, editedScale,
			         ScreenManager::colorTextMuted(), editedText);
		} else {
			drawText(x, newY, 0.5f, editedScale, editedScale, ScreenManager::colorTextMuted(), editedText);
			newY += 12.0f;
		}
	}
	return newY;
}

float MessageScreen::drawAttachments(const Discord::Message &msg, float x, float y, float maxWidth) {
	if (msg.isComponentsV2()) {
		return y;
	}

	const bool revealed = revealedSpoilers.count(msg.id) > 0;
	float newY = y;
	for (const auto &attach : msg.attachments) {
		newY = drawAttachment(attach, x, newY, maxWidth, revealed);
	}
	return newY;
}

float MessageScreen::drawAttachment(const Discord::Attachment &attach, float x, float y, float maxWidth,
                                    bool revealed) {
	const bool hidden = attach.spoiler && !revealed;

	if (!isImageAttachment(attach)) {
		const std::string name = hidden ? TR("message.spoiler") : attach.filename;
		drawText(x, y, 0.5f, 0.35f, 0.35f, ScreenManager::colorTextMuted(),
		         Core::I18n::format(TR("message.file"), name));
		return y + 12.0f;
	}

	const auto info = ImageManager::getInstance().getImageInfo(attachmentUrl(attach));
	float drawW = 0.0f;
	float drawH = 0.0f;
	fitAttachment(attach, info, maxWidth, drawW, drawH);

	if (y + drawH >= -30.0f && y <= 240.0f + 10.0f) {
		drawAttachmentImage(attach, info, x, y, drawW, drawH, hidden);
	}
	return y + drawH + 4.0f;
}

float MessageScreen::drawStickers(const Discord::Message &msg, float x, float y, float maxWidth) {
	if (msg.stickers.empty()) {
		return y;
	}

	float newY = y;
	for (const auto &sticker : msg.stickers) {
		const float stickerSize = STICKER_SIZE;
		UI::ImageManager::ImageInfo info = UI::ImageManager::getInstance().getImageInfo(stickerUrl(sticker));
		if (info.tex) {
			float uMax = (float)info.originalW / info.tex->width;
			float vMax = (float)info.originalH / info.tex->height;
			Tex3DS_SubTexture subtex = {(u16)info.originalW, (u16)info.originalH, 0.0f, 1.0f, uMax, 1.0f - vMax};
			const C2D_Image img = {info.tex, &subtex};
			C2D_DrawImageAt(img, x, newY, 0.5f, nullptr, stickerSize / info.originalW, stickerSize / info.originalH);
			markDrawnIfVisible(info, newY, stickerSize);
			newY += stickerSize + 4.0f;
		} else if (info.failed) {
			u32 stickerBg = (Config::getInstance().getThemeType() == 1) ? C2D_Color32(255, 235, 235, 255)
			                                                            : C2D_Color32(60, 40, 40, 255);
			C2D_DrawRectSolid(x, newY, 0.5f, stickerSize, stickerSize, stickerBg);
			drawText(x + 5, newY + (stickerSize / 2) - 6, 0.55f, 0.3f, 0.3f, ScreenManager::colorError(),
			         TR("message.sticker_failed"));
			newY += stickerSize + 4.0f;
		} else {
			prefetchSticker(sticker, Network::RequestPriority::INTERACTIVE);
			u32 stickerBg = ScreenManager::colorBackgroundDark();
			C2D_DrawRectSolid(x, newY, 0.5f, stickerSize, stickerSize, stickerBg);
			drawText(x + 5, newY + (stickerSize / 2) - 6, 0.55f, 0.3f, 0.3f, ScreenManager::colorTextMuted(),
			         TR("common.loading"));
			newY += stickerSize + 4.0f;
		}
	}
	return newY;
}

namespace {
constexpr float POLL_PAD = 8.0f;
constexpr float POLL_ROW_H = 24.0f;
constexpr float POLL_ROW_GAP = 4.0f;
constexpr float POLL_LINE_H = 14.0f;

bool drawEmojiGlyph(const Discord::Emoji &emoji, float x, float y, float box, float z) {
	UI::EmojiManager &mgr = UI::EmojiManager::getInstance();
	EmojiManager::EmojiInfo info;
	if (emoji.id.empty()) {
		if (emoji.hex.empty()) {
			const_cast<Discord::Emoji &>(emoji).hex = Utils::Utf8::utf8ToHex(emoji.name);
		}
		info = mgr.getTwemojiInfo(emoji.hex);
	} else {
		info = mgr.getEmojiInfo(emoji.id, emoji.animated);
	}

	if (info.tex) {
		float uMax = (float)info.originalW / info.tex->width;
		float vMax = (float)info.originalH / info.tex->height;
		Tex3DS_SubTexture subtex = {(u16)info.originalW, (u16)info.originalH, 0.0f, 1.0f, uMax, 1.0f - vMax};
		float scale = std::min(box / info.originalW, box / info.originalH);
		float dx = x + (box - info.originalW * scale) / 2.0f;
		float dy = y + (box - info.originalH * scale) / 2.0f;
		C2D_DrawImageAt({info.tex, &subtex}, dx, dy, z, nullptr, scale, scale);
		UI::ImageManager::getInstance().markDrawn(info.animation);
		return true;
	}

	if (!emoji.id.empty()) {
		mgr.prefetchEmoji(emoji.id, emoji.animated);
	}
	return false;
}

bool pollEnded(const Discord::Poll &poll) {
	return !poll.expiry.empty() &&
	       difftime(UI::MessageUtils::parseISO8601(poll.expiry), UI::MessageUtils::getUtcNow()) <= 0;
}

std::string pollTimeLeft(const Discord::Poll &poll) {
	if (poll.expiry.empty()) {
		return "";
	}
	double remaining = difftime(UI::MessageUtils::parseISO8601(poll.expiry), UI::MessageUtils::getUtcNow());
	if (remaining <= 0) {
		return TR("poll.closed");
	}
	if (remaining < 3600) {
		return Core::I18n::getInstance().format(TR("poll.minutes_left"), std::to_string((int)(remaining / 60) + 1));
	}
	if (remaining < 86400 * 2) {
		return Core::I18n::getInstance().format(TR("poll.hours_left"), std::to_string((int)(remaining / 3600)));
	}
	return Core::I18n::getInstance().format(TR("poll.days_left"), std::to_string((int)(remaining / 86400)));
}
} // namespace

float MessageScreen::calculatePollHeight(const Discord::Poll &poll, float maxWidth) {
	float innerWidth = maxWidth - POLL_PAD * 2.0f;
	float h = POLL_PAD;
	h += UI::MessageUtils::wrapText(poll.question, innerWidth, 0.45f).size() * POLL_LINE_H;
	h += POLL_LINE_H;
	h += poll.answers.size() * (POLL_ROW_H + POLL_ROW_GAP);
	h += POLL_LINE_H + 3.0f;
	return h;
}

float MessageScreen::drawPoll(const Discord::Message &msg, float x, float y, float maxWidth, bool isSelected,
                              const MessageRenderCache *renderCache) {
	const Discord::Poll &poll = msg.poll;
	bool cached = renderCache && renderCache->pollHeight > 0.0f;
	float height = cached ? renderCache->pollHeight : calculatePollHeight(poll, maxWidth);
	float innerWidth = maxWidth - POLL_PAD * 2.0f;

	u32 cardColor = isSelected ? ScreenManager::colorBackgroundDark() : ScreenManager::colorBackgroundLight();
	u32 rowColor = isSelected ? ScreenManager::colorBackgroundLight() : ScreenManager::colorBackgroundDark();

	drawRoundedRect(x, y, 0.44f, maxWidth, height, 6.0f, cardColor);

	float textY = y + POLL_PAD;
	std::vector<std::string> wrappedFallback;
	if (!cached) {
		wrappedFallback = UI::MessageUtils::wrapText(poll.question, innerWidth, 0.45f);
	}
	const std::vector<std::string> &questionLines = cached ? renderCache->pollQuestionLines : wrappedFallback;
	for (const auto &line : questionLines) {
		drawText(x + POLL_PAD, textY, 0.45f, 0.45f, 0.45f, ScreenManager::colorText(), line);
		textY += POLL_LINE_H;
	}

	drawText(x + POLL_PAD, textY, 0.45f, 0.35f, 0.35f, ScreenManager::colorTextMuted(),
	         TR(poll.allowMultiselect ? "poll.select_multiple" : "poll.select_one"));
	textY += POLL_LINE_H;

	int totalVotes = 0;
	for (const auto &answer : poll.answers) {
		totalVotes += answer.count;
	}

	bool voted = false;
	for (const auto &answer : poll.answers) {
		if (answer.meVoted) {
			voted = true;
			break;
		}
	}
	bool showResults = voted || poll.finalized;

	bool active = pollMode && isSelected;

	for (size_t i = 0; i < poll.answers.size(); i++) {
		const Discord::PollAnswer &answer = poll.answers[i];
		bool highlighted = active && (int)i == pollAnswerIndex;

		if (highlighted) {
			drawRoundedRect(x + POLL_PAD - 2.0f, textY - 2.0f, 0.45f, innerWidth + 4.0f, POLL_ROW_H + 4.0f, 5.0f,
			                ScreenManager::colorAccent());
		}

		drawRoundedRect(x + POLL_PAD, textY, 0.451f, innerWidth, POLL_ROW_H, 4.0f, rowColor);

		if (showResults && totalVotes > 0) {
			float ratio = (float)answer.count / totalVotes;
			if (ratio > 0.0f) {
				drawRoundedRect(x + POLL_PAD, textY, 0.46f, std::max(8.0f, innerWidth * ratio), POLL_ROW_H, 4.0f,
				                answer.meVoted ? ScreenManager::colorAccent() : ScreenManager::colorSelection());
			}
		}

		float labelX = x + POLL_PAD + 6.0f;
		if (!answer.emoji.name.empty() || !answer.emoji.id.empty()) {
			drawEmojiGlyph(answer.emoji, labelX, textY + 4.0f, 16.0f, 0.48f);
			labelX += 20.0f;
		}

		std::string countStr = showResults ? std::to_string(answer.count) : "";
		float countW = countStr.empty() ? 0.0f : UI::measureText(countStr, 0.4f, 0.4f);
		float labelMax = x + POLL_PAD + innerWidth - countW - 10.0f - labelX;
		auto lines = UI::MessageUtils::wrapText(answer.text, labelMax, 0.4f);
		drawText(labelX, textY + 6.0f, 0.48f, 0.4f, 0.4f, ScreenManager::colorText(),
		         lines.empty() ? answer.text : lines.front());

		if (!countStr.empty()) {
			drawText(x + POLL_PAD + innerWidth - countW - 6.0f, textY + 6.0f, 0.48f, 0.4f, 0.4f,
			         answer.meVoted ? ScreenManager::colorText() : ScreenManager::colorTextMuted(), countStr);
		}

		textY += POLL_ROW_H + POLL_ROW_GAP;
	}

	std::string footer = std::to_string(totalVotes) + TR("poll.votes");
	std::string timeLeft = pollTimeLeft(poll);
	if (!timeLeft.empty()) {
		footer += "  ・  " + timeLeft;
	}
	drawText(x + POLL_PAD, textY, 0.45f, 0.35f, 0.35f, ScreenManager::colorTextMuted(), footer);

	return y + height;
}

void MessageScreen::submitPollVote(int answerIndex) {
	if (selectedIndex < 0 || selectedIndex >= (int)messages.size()) {
		return;
	}

	Discord::Message &msg = messages[selectedIndex];
	if (!msg.hasPoll || answerIndex < 0 || answerIndex >= (int)msg.poll.answers.size()) {
		return;
	}
	if (pollEnded(msg.poll)) {
		return;
	}

	Discord::PollAnswer &target = msg.poll.answers[answerIndex];
	bool select = !target.meVoted;

	if (!msg.poll.allowMultiselect) {
		for (auto &answer : msg.poll.answers) {
			if (answer.meVoted && &answer != &target) {
				answer.meVoted = false;
				answer.count = std::max(0, answer.count - 1);
			}
		}
	}
	target.meVoted = select;
	target.count = std::max(0, target.count + (select ? 1 : -1));

	std::vector<int> answerIds;
	for (const auto &answer : msg.poll.answers) {
		if (answer.meVoted) {
			answerIds.push_back(answer.id);
		}
	}

	Discord::DiscordClient::getInstance().votePoll(channelId, msg.id, answerIds);
	rebuildLayoutCache();
}

void MessageScreen::drawControl(const Discord::MessageControl &control, float x, float y, float width,
                                const BlockPass &pass) {
	const bool hidden = control.hidden && !pass.revealed;
	const bool pending =
	    interactionPending && pass.control == interactionControl && pass.msg.id == interactionMessageId;
	const float height = control.isButton() ? BUTTON_H : SELECT_H;

	if (componentMode && pass.selected && pass.control == componentIndex) {
		drawRoundedRect(x - 2.0f, y - 2.0f, 0.45f, width + 4.0f, height + 4.0f, 6.0f, ScreenManager::colorText());
		componentCursorTop = y + currentScrollY;
		componentCursorHeight = height;
	}

	if (hidden || control.isButton()) {
		const u32 fill = hidden ? COLOR_NEUTRAL : buttonColor(control);
		drawRoundedRect(x, y, 0.46f, width, height, 4.0f, (control.disabled || pending) ? dimmed(fill) : fill);
	} else {
		const u32 fill = ScreenManager::colorBackgroundDark();
		drawRoundedRect(x, y, 0.455f, width, height, 4.0f, COLOR_NEUTRAL);
		drawRoundedRect(x + 1.0f, y + 1.0f, 0.46f, width - 2.0f, height - 2.0f, 3.0f,
		                (control.disabled || pending) ? dimmed(fill) : fill);
	}
	if (hidden) {
		return;
	}

	if (!control.isButton()) {
		const bool chosen = !control.chosenLabel.empty();
		std::string text = control.chosenLabel;
		if (!chosen) {
			text = control.label.empty() ? TR("message.select_placeholder") : control.label;
		}
		drawRichText(x + 6.0f, y + 6.0f, 0.48f, BUTTON_SCALE, BUTTON_SCALE,
		             chosen ? ScreenManager::colorText() : ScreenManager::colorTextMuted(),
		             getTruncatedRichText(text, width - 24.0f, BUTTON_SCALE, BUTTON_SCALE));
		drawText(x + width - 14.0f, y + 7.0f, 0.48f, 0.3f, 0.3f, ScreenManager::colorTextMuted(), "▼");
		return;
	}

	const u32 textColor =
	    (control.disabled || pending) ? dimmed(ScreenManager::colorWhite()) : ScreenManager::colorWhite();

	float labelX = x + BUTTON_PAD;
	float labelEnd = x + width - BUTTON_PAD;
	if (hasEmoji(control.emoji)) {
		drawEmojiGlyph(control.emoji, labelX, y + 3.0f, BUTTON_EMOJI, 0.48f);
		labelX += BUTTON_EMOJI + 3.0f;
	}
	if (control.style == Discord::ButtonStyle::LINK) {
		labelEnd -= BUTTON_LINK_ICON;
		C3D_Tex *icon =
		    UI::ImageManager::getInstance().getLocalImage("romfs:/discord-icons/arrow-angle-right-up.png", true);
		if (icon) {
			const float iconSize = 8.0f;
			Tex3DS_SubTexture subtex = {(u16)icon->width, (u16)icon->height, 0.0f, 1.0f, 1.0f, 0.0f};
			C2D_Image img = {icon, &subtex};
			C2D_ImageTint tint;
			C2D_PlainImageTint(&tint, textColor, 1.0f);
			C2D_DrawImageAt(img, labelEnd + 4.0f, y + 6.0f, 0.48f, &tint, iconSize / icon->width,
			                iconSize / icon->height);
		}
	}
	const std::string label = buttonLabel(control);
	if (!label.empty()) {
		// The button was sized to this label, so rounding alone must not cut it short.
		drawRichText(labelX, y + 5.0f, 0.48f, BUTTON_SCALE, BUTTON_SCALE, textColor,
		             getTruncatedRichText(label, labelEnd - labelX + 1.0f, BUTTON_SCALE, BUTTON_SCALE));
	}
}

float MessageScreen::layoutBlocks(const std::vector<Discord::MessageBlock> &blocks, float x, float y, float width,
                                  BlockPass &pass) {
	using Kind = Discord::MessageBlock::Kind;

	for (size_t b = 0; b < blocks.size(); b++) {
		const Discord::MessageBlock &block = blocks[b];
		if (b > 0 && block.kind != Kind::SEPARATOR && blocks[b - 1].kind != Kind::SEPARATOR) {
			y += BLOCK_GAP;
		}

		if (block.kind == Kind::TEXT) {
			const bool hasThumbnail = block.thumbnail >= 0;
			const bool hasButton = !block.controls.empty();
			float accessoryW = 0.0f;
			if (hasThumbnail) {
				accessoryW = THUMBNAIL_SIZE;
			} else if (hasButton) {
				accessoryW = buttonWidth(block.controls[0], width / 2.0f);
			}
			const float textW = (hasThumbnail || hasButton) ? width - accessoryW - ACCESSORY_GAP : width;

			UI::MarkdownRenderer::LayoutRef layout;
			if (pass.cache && pass.text < pass.cache->blockLayouts.size()) {
				layout = pass.cache->blockLayouts[pass.text];
			} else {
				layout = UI::MarkdownRenderer::get(block.text, textW, 0.4f);
				if (pass.layouts) {
					pass.layouts->push_back(layout);
				}
			}
			pass.text++;

			float height = layout->height;
			if (pass.draw) {
				UI::MarkdownRenderer::draw(*layout, x, y, 0.5f, ScreenManager::colorText(), (size_t)-1, pass.revealed);
			}
			if (hasThumbnail) {
				const Discord::Attachment &thumbnail = pass.msg.attachments[block.thumbnail];
				if (pass.draw) {
					drawThumbnail(thumbnail, x + width - accessoryW, y, thumbnail.spoiler && !pass.revealed);
				}
				height = std::max(height, THUMBNAIL_SIZE);
			} else if (hasButton) {
				if (pass.draw) {
					drawControl(block.controls[0], x + width - accessoryW, y, accessoryW, pass);
				}
				pass.control++;
				height = std::max(height, BUTTON_H);
			}
			y += height;
		} else if (block.kind == Kind::MEDIA) {
			for (int index : block.attachments) {
				const Discord::Attachment &attach = pass.msg.attachments[index];
				y = pass.draw ? drawAttachment(attach, x, y, width, pass.revealed)
				              : y + attachmentHeight(attach, width);
			}
		} else if (block.kind == Kind::SEPARATOR) {
			float gap = block.largeSpacing ? 16.0f : 8.0f;
			if (!block.divider) {
				gap *= 2.0f;
			}
			if (pass.draw && block.divider) {
				C2D_DrawRectSolid(x, y + (gap / 2.0f) - 0.5f, 0.46f, width, 1.0f, ScreenManager::colorSeparator());
			}
			y += gap;
		} else if (block.kind == Kind::CONTROLS) {
			float rowX = x;
			for (const auto &control : block.controls) {
				if (control.isButton()) {
					const float buttonW = buttonWidth(control, width);
					if (rowX > x && rowX + buttonW > x + width) {
						rowX = x;
						y += BUTTON_H + BUTTON_GAP;
					}
					if (pass.draw) {
						drawControl(control, rowX, y, buttonW, pass);
					}
					rowX += buttonW + BUTTON_GAP;
				} else {
					if (pass.draw) {
						drawControl(control, x, y, std::min(width, SELECT_MAX_W), pass);
					}
					y += SELECT_H;
				}
				pass.control++;
			}
			if (rowX > x) {
				y += BUTTON_H;
			}
		} else if (block.kind == Kind::CONTAINER) {
			const float barW = block.accentColor >= 0 ? CONTAINER_BAR : 0.0f;
			const float innerX = x + barW + CONTAINER_PAD;
			const float innerW = width - barW - CONTAINER_PAD * 2.0f;

			float innerH = 0.0f;
			if (pass.draw) {
				BlockPass measure = pass;
				measure.draw = false;
				innerH = layoutBlocks(block.children, 0.0f, 0.0f, innerW, measure);

				const float boxH = innerH + CONTAINER_PAD * 2.0f;
				C2D_DrawRectSolid(x, y, 0.4f, width, boxH, ScreenManager::colorEmbed());
				if (block.accentColor >= 0) {
					const int color = block.accentColor;
					C2D_DrawRectSolid(x, y, 0.45f, CONTAINER_BAR, boxH,
					                  C2D_Color32((color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF, 255));
				}
				layoutBlocks(block.children, innerX, y + CONTAINER_PAD, innerW, pass);
			} else {
				innerH = layoutBlocks(block.children, 0.0f, 0.0f, innerW, pass);
			}
			y += innerH + CONTAINER_PAD * 2.0f;
		}
	}
	return y;
}

std::vector<Discord::MessageControl *> MessageScreen::selectedControls() {
	std::vector<Discord::MessageControl *> controls;
	if (selectedIndex >= 0 && selectedIndex < (int)messages.size()) {
		collectControls(messages[selectedIndex].blocks, controls);
	}
	return controls;
}

bool MessageScreen::canUseControl(const Discord::MessageControl &control) const {
	return control.canActivate() && (!control.hidden || revealedSpoilers.count(messages[selectedIndex].id) > 0);
}

bool MessageScreen::enterComponentMode() {
	const auto controls = selectedControls();
	for (size_t i = 0; i < controls.size(); i++) {
		if (canUseControl(*controls[i])) {
			componentMode = true;
			componentIndex = (int)i;
			componentCursorHeight = 0.0f;
			return true;
		}
	}
	return false;
}

void MessageScreen::moveComponentCursor(int step) {
	const auto controls = selectedControls();
	for (int i = componentIndex + step; i >= 0 && i < (int)controls.size(); i += step) {
		if (canUseControl(*controls[i])) {
			componentIndex = i;
			componentCursorHeight = 0.0f;
			return;
		}
	}
}

void MessageScreen::activateControl() {
	const auto controls = selectedControls();
	if (interactionPending || componentIndex >= (int)controls.size()) {
		return;
	}

	Discord::MessageControl &control = *controls[componentIndex];
	if (!control.url.empty()) {
		linkPopupUrl = control.url;
	} else if (control.isButton()) {
		sendInteraction(control, {}, "");
	} else {
		openSelectPicker(control);
	}
}

void MessageScreen::sendInteraction(Discord::MessageControl &control, const std::vector<std::string> &values,
                                    const std::string &label) {
	interactionPending = true;
	interactionSentAt = osGetTime();
	interactionNonce = std::to_string(interactionSentAt);
	interactionMessageId = messages[selectedIndex].id;
	interactionCustomId = control.customId;
	interactionControl = componentIndex;

	if (!control.isButton()) {
		revertChosen = control.chosen;
		revertChosenLabel = control.chosenLabel;
		control.chosen = values;
		control.chosenLabel = label;
	}

	Discord::DiscordClient::getInstance().sendComponentInteraction(
	    messages[selectedIndex], control, values, interactionNonce,
	    [this, token = aliveToken, nonce = interactionNonce](bool success) {
		    if (!success && *token) {
			    onInteractionResult(nonce, Discord::InteractionResult::FAILURE);
		    }
	    });
}

void MessageScreen::onInteractionResult(const std::string &nonce, Discord::InteractionResult result) {
	std::lock_guard<std::recursive_mutex> lock(messageMutex);
	if (nonce.empty() || nonce != interactionNonce) {
		return;
	}

	if (result == Discord::InteractionResult::MODAL) {
		interactionToast = "message.interaction_modal";
	} else if (result == Discord::InteractionResult::FAILURE && interactionPending) {
		interactionToast = "message.interaction_failed";
		for (auto &msg : messages) {
			if (msg.id != interactionMessageId) {
				continue;
			}
			std::vector<Discord::MessageControl *> controls;
			collectControls(msg.blocks, controls);
			if (interactionControl < (int)controls.size() &&
			    controls[interactionControl]->customId == interactionCustomId &&
			    !controls[interactionControl]->isButton()) {
				controls[interactionControl]->chosen = revertChosen;
				controls[interactionControl]->chosenLabel = revertChosenLabel;
			}
			break;
		}
	}

	interactionPending = false;
	Utils::requestRedraw();
}

std::vector<Discord::SelectOption> MessageScreen::selectTargets(const Discord::MessageControl &control) {
	namespace Type = Discord::ComponentType;

	std::vector<Discord::SelectOption> options;
	const auto add = [&options](const std::string &label, const std::string &value) {
		if (!label.empty()) {
			Discord::SelectOption option;
			option.label = label;
			option.value = value;
			options.push_back(std::move(option));
		}
	};

	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	const Discord::Guild *guild = client.getGuildPtr(guildId);
	const bool users = control.type == Type::USER_SELECT || control.type == Type::MENTIONABLE_SELECT;
	const bool roles = control.type == Type::ROLE_SELECT || control.type == Type::MENTIONABLE_SELECT;

	if (users && guild) {
		for (const auto &member : guild->members) {
			if (!member.nickname.empty()) {
				add(member.nickname, member.user_id);
			} else {
				add(member.globalName.empty() ? member.username : member.globalName, member.user_id);
			}
		}
	} else if (users) {
		const Discord::User self = client.getCurrentUser();
		add(self.global_name.empty() ? self.username : self.global_name, self.id);
		for (const auto &user : client.getChannel(channelId).recipients) {
			add(user.global_name.empty() ? user.username : user.global_name, user.id);
		}
	}

	if (roles && guild) {
		for (const auto &role : guild->roles) {
			if (role.id != guild->id) {
				add("@" + role.name, role.id);
			}
		}
	}

	if (control.type == Type::CHANNEL_SELECT && guild) {
		for (const auto &channel : guild->channels) {
			const auto &types = control.channelTypes;
			if (channel.viewable &&
			    (types.empty() || std::find(types.begin(), types.end(), channel.type) != types.end())) {
				add(MessageUtils::getChannelDisplayName(channel), channel.id);
			}
		}
	}

	std::sort(options.begin(), options.end(),
	          [](const Discord::SelectOption &a, const Discord::SelectOption &b) { return a.label < b.label; });
	return options;
}

void MessageScreen::openSelectPicker(const Discord::MessageControl &control) {
	const bool hasStaticOptions = control.type == Discord::ComponentType::STRING_SELECT ||
	                              control.type == Discord::ComponentType::RADIO_GROUP ||
	                              control.type == Discord::ComponentType::CHECKBOX_GROUP;
	picker.options = hasStaticOptions ? control.options : selectTargets(control);
	if (picker.options.empty()) {
		ScreenManager::getInstance().showToast(TR("message.select_empty"));
		return;
	}

	picker.chosen = control.chosen;
	picker.minValues = control.minValues;
	picker.maxValues = control.maxValues;
	// One required choice sends straight away; anything else needs a way to say it is finished.
	picker.multi =
	    control.maxValues > 1 || control.minValues == 0 || control.type == Discord::ComponentType::CHECKBOX_GROUP;
	picker.cursor = 0;
	picker.first = 0;
	picker.open = true;
}

void MessageScreen::updateSelectPicker(u32 kDown, u32 kHeld) {
	int step = 0;
	if (kDown & (KEY_DOWN | KEY_UP)) {
		step = (kDown & KEY_DOWN) ? 1 : -1;
		keyRepeatTimer = 0;
	} else if (kHeld & (KEY_DOWN | KEY_UP)) {
		keyRepeatTimer++;
		if (keyRepeatTimer >= REPEAT_INITIAL_DELAY && (keyRepeatTimer - REPEAT_INITIAL_DELAY) % REPEAT_INTERVAL == 0) {
			step = (kHeld & KEY_DOWN) ? 1 : -1;
		}
	} else {
		keyRepeatTimer = 0;
	}

	const int optionCount = (int)picker.options.size();
	const int rows = optionCount + (picker.multi ? 1 : 0);
	picker.cursor = std::clamp(picker.cursor + step, 0, rows - 1);
	if (picker.cursor < picker.first) {
		picker.first = picker.cursor;
	} else if (picker.cursor >= picker.first + PICKER_ROWS) {
		picker.first = picker.cursor - PICKER_ROWS + 1;
	}

	if (kDown & KEY_B) {
		picker.open = false;
		return;
	}
	if (!(kDown & KEY_A)) {
		return;
	}

	if (picker.cursor == optionCount) {
		submitSelectPicker();
		return;
	}

	const std::string &value = picker.options[picker.cursor].value;
	if (!picker.multi) {
		picker.chosen = {value};
		submitSelectPicker();
		return;
	}

	auto it = std::find(picker.chosen.begin(), picker.chosen.end(), value);
	if (it != picker.chosen.end()) {
		picker.chosen.erase(it);
	} else if (picker.maxValues == 1) {
		picker.chosen = {value};
	} else if ((int)picker.chosen.size() < picker.maxValues) {
		picker.chosen.push_back(value);
	}
}

void MessageScreen::submitSelectPicker() {
	std::vector<std::string> values;
	std::string label;
	for (const auto &option : picker.options) {
		if (std::find(picker.chosen.begin(), picker.chosen.end(), option.value) != picker.chosen.end()) {
			values.push_back(option.value);
			label += (label.empty() ? "" : ", ") + option.label;
		}
	}
	if ((int)values.size() < picker.minValues) {
		return;
	}

	picker.open = false;
	if (modalOpen) {
		if (modalCursor >= 0 && modalCursor < (int)modal.fields.size()) {
			modal.fields[modalCursor].control.chosen = values;
			modal.fields[modalCursor].control.chosenLabel = label;
		}
		return;
	}
	const auto controls = selectedControls();
	if (componentIndex < (int)controls.size()) {
		sendInteraction(*controls[componentIndex], values, label);
	}
}

void MessageScreen::onModalCreate(const Discord::Modal &incoming) {
	std::lock_guard<std::recursive_mutex> lock(messageMutex);
	if ((!incoming.nonce.empty() && incoming.nonce != interactionNonce) ||
	    (!incoming.channelId.empty() && incoming.channelId != channelId)) {
		return;
	}

	modal = incoming;
	for (auto &field : modal.fields) {
		if (!field.control.chosen.empty() && field.control.chosenLabel.empty()) {
			const auto options = field.control.options.empty() ? selectTargets(field.control) : field.control.options;
			for (const auto &opt : options) {
				if (std::find(field.control.chosen.begin(), field.control.chosen.end(), opt.value) !=
				    field.control.chosen.end()) {
					field.control.chosenLabel += (field.control.chosenLabel.empty() ? "" : ", ") + opt.label;
				}
			}
		}
	}

	modalCursor = 0;
	while (modalCursor < (int)modal.fields.size() && !canSelectModalRow(modalCursor)) {
		modalCursor++;
	}
	modalFirst = 0;
	modalOpen = true;
	picker.open = false;
	interactionPending = false;
	Utils::requestRedraw();
}

bool MessageScreen::canSelectModalRow(int row) const {
	if (row < 0 || row > (int)modal.fields.size()) {
		return false;
	}
	if (row == (int)modal.fields.size()) {
		return true;
	}
	const auto &field = modal.fields[row];
	return field.wrapperType != Discord::ComponentType::TEXT_DISPLAY &&
	       field.control.type != Discord::ComponentType::FILE_UPLOAD;
}

bool MessageScreen::canSubmitModal() const {
	for (const auto &field : modal.fields) {
		if (field.wrapperType == Discord::ComponentType::TEXT_DISPLAY ||
		    field.control.type == Discord::ComponentType::CHECKBOX) {
			continue;
		}
		if (field.control.type == Discord::ComponentType::FILE_UPLOAD) {
			if (field.required) {
				return false;
			}
			continue;
		}
		if (field.control.type == Discord::ComponentType::TEXT_INPUT) {
			size_t cursor = 0;
			int count = 0;
			while (cursor < field.value.size()) {
				Utils::Utf8::decodeNext(field.value, cursor);
				count++;
			}
			if (field.required && count == 0) {
				return false;
			}
			if (count > 0 && count < field.minLength) {
				return false;
			}
			if (field.required && count < field.minLength) {
				return false;
			}
			continue;
		}
		const int minReq = field.required ? std::max(1, field.control.minValues) : 0;
		if ((int)field.control.chosen.size() < minReq) {
			return false;
		}
	}
	return true;
}

void MessageScreen::updateModal(u32 kDown, u32 kHeld, std::unique_lock<std::recursive_mutex> &updateLock) {
	int step = 0;
	if (kDown & (KEY_DOWN | KEY_UP)) {
		step = (kDown & KEY_DOWN) ? 1 : -1;
		keyRepeatTimer = 0;
	} else if (kHeld & (KEY_DOWN | KEY_UP)) {
		keyRepeatTimer++;
		if (keyRepeatTimer >= REPEAT_INITIAL_DELAY && (keyRepeatTimer - REPEAT_INITIAL_DELAY) % REPEAT_INTERVAL == 0) {
			step = (kHeld & KEY_DOWN) ? 1 : -1;
		}
	} else {
		keyRepeatTimer = 0;
	}

	const int rows = (int)modal.fields.size() + 1;
	if (step != 0) {
		for (int next = modalCursor + step; next >= 0 && next < rows; next += step) {
			if (canSelectModalRow(next)) {
				modalCursor = next;
				break;
			}
		}
	}

	if (kDown & KEY_B) {
		modalOpen = false;
		return;
	}
	if (!(kDown & KEY_A)) {
		return;
	}

	if (modalCursor == (int)modal.fields.size()) {
		submitModal();
		return;
	}
	if (modalCursor < 0 || modalCursor >= (int)modal.fields.size()) {
		return;
	}

	Discord::ModalField &field = modal.fields[modalCursor];
	if (field.control.type == Discord::ComponentType::TEXT_INPUT) {
		const std::string hint = !field.placeholder.empty() ? field.placeholder : field.label;
		const bool multiline = field.control.style == 2;
		const int maxLen = std::clamp(field.maxLength, 1, 2000);
		const std::string initial = field.value;

		updateLock.unlock();
		auto res = runKeyboard(hint, initial, multiline, maxLen, TR("common.ok"));
		updateLock.lock();

		if (res.button == SWKBD_BUTTON_RIGHT) {
			field.value = res.text;
		}
	} else if (field.control.type == Discord::ComponentType::CHECKBOX) {
		field.checked = !field.checked;
	} else {
		openSelectPicker(field.control);
	}
}

void MessageScreen::submitModal() {
	if (!canSubmitModal() || interactionPending) {
		return;
	}

	modalOpen = false;
	interactionPending = true;
	interactionSentAt = osGetTime();
	interactionNonce = std::to_string(interactionSentAt);
	interactionMessageId.clear();
	interactionCustomId = modal.customId;
	interactionControl = -1;

	Discord::DiscordClient::getInstance().sendModalSubmit(
	    modal, interactionNonce, [this, token = aliveToken, nonce = interactionNonce](bool success) {
		    if (!success && *token) {
			    onInteractionResult(nonce, Discord::InteractionResult::FAILURE);
		    }
	    });
}

void MessageScreen::renderModal() {
	if (!modalOpen) {
		return;
	}

	drawOverlay(0.98f);

	const auto rowHeight = [this](int row) -> float {
		if (row == (int)modal.fields.size()) {
			return 24.0f;
		}
		const auto &field = modal.fields[row];
		if (field.wrapperType == Discord::ComponentType::TEXT_DISPLAY ||
		    field.control.type == Discord::ComponentType::CHECKBOX) {
			return 22.0f;
		}
		return 32.0f;
	};

	const int rows = (int)modal.fields.size() + 1;
	const float maxContentH = 192.0f;
	if (modalCursor < modalFirst) {
		modalFirst = modalCursor;
	}
	while (modalFirst < modalCursor) {
		float h = 0.0f;
		for (int r = modalFirst; r <= modalCursor; r++) {
			h += rowHeight(r);
		}
		if (h <= maxContentH) {
			break;
		}
		modalFirst++;
	}

	float contentH = 0.0f;
	int visibleEnd = modalFirst;
	while (visibleEnd < rows) {
		const float rh = rowHeight(visibleEnd);
		if (visibleEnd > modalFirst && contentH + rh > maxContentH) {
			break;
		}
		contentH += rh;
		visibleEnd++;
	}

	const float headerH = 22.0f;
	const float menuW = 350.0f;
	const float menuH = headerH + contentH + 10.0f;
	const float menuX = (400.0f - menuW) / 2.0f;
	const float menuY = (240.0f - menuH) / 2.0f;

	drawPopupBackground(menuX, menuY, menuW, menuH, 0.99f);

	drawRichText(menuX + 10.0f, menuY + 5.0f, 0.996f, 0.45f, 0.45f, ScreenManager::colorText(),
	             getTruncatedRichText(modal.title, menuW - 20.0f, 0.45f, 0.45f));
	C2D_DrawRectSolid(menuX + 8.0f, menuY + headerH, 0.995f, menuW - 16.0f, 1.0f, ScreenManager::colorSeparator());

	float itemY = menuY + headerH + 4.0f;
	for (int row = modalFirst; row < visibleEnd; row++) {
		const float rh = rowHeight(row);
		const bool isSelected = row == modalCursor;

		if (row == (int)modal.fields.size()) {
			const bool valid = canSubmitModal();
			const u32 bg = isSelected
			                   ? (valid ? ScreenManager::colorSelection() : dimmed(ScreenManager::colorSelection()))
			                   : (valid ? COLOR_NEUTRAL : dimmed(COLOR_NEUTRAL));
			const u32 fg = valid ? ScreenManager::colorWhite() : dimmed(ScreenManager::colorWhite());
			drawRoundedRect(menuX + 8.0f, itemY + 2.0f, 0.995f, menuW - 16.0f, 20.0f, 4.0f, bg);
			drawCenteredRichText(itemY + 5.0f, 0.996f, 0.45f, 0.45f, fg, TR("common.send"), 400.0f);
			itemY += rh;
			continue;
		}

		const Discord::ModalField &field = modal.fields[row];
		if (field.wrapperType == Discord::ComponentType::TEXT_DISPLAY) {
			std::string clean = Utils::Markdown::stripFormatting(field.label);
			std::replace(clean.begin(), clean.end(), '\n', ' ');
			std::replace(clean.begin(), clean.end(), '\r', ' ');
			drawRichText(menuX + 10.0f, itemY + 4.0f, 0.996f, 0.38f, 0.38f, ScreenManager::colorTextMuted(),
			             getTruncatedRichText(clean, menuW - 20.0f, 0.38f, 0.38f));
			itemY += rh;
			continue;
		}

		if (field.control.type == Discord::ComponentType::CHECKBOX) {
			drawPopupMenuItem(menuX + 8.0f, itemY, menuW - 16.0f, 20.0f, 0.995f, isSelected,
			                  ScreenManager::colorSelection());
			const float boxX = menuX + 14.0f;
			const float boxY = itemY + 4.0f;
			const u32 borderColor =
			    isSelected ? ScreenManager::colorWhite()
			               : (field.checked ? ScreenManager::colorAccent() : ScreenManager::colorTextMuted());
			const u32 fillColor = field.checked ? ScreenManager::colorAccent() : ScreenManager::colorBackgroundDark();
			C2D_DrawRectSolid(boxX, boxY, 0.996f, 12.0f, 12.0f, borderColor);
			C2D_DrawRectSolid(boxX + 1.0f, boxY + 1.0f, 0.997f, 10.0f, 10.0f, fillColor);
			if (field.checked) {
				const u32 checkColor = ScreenManager::colorWhite();
				C2D_DrawLine(boxX + 2.5f, boxY + 6.0f, checkColor, boxX + 5.0f, boxY + 8.5f, checkColor, 1.6f, 0.998f);
				C2D_DrawLine(boxX + 4.5f, boxY + 8.5f, checkColor, boxX + 9.5f, boxY + 3.5f, checkColor, 1.6f, 0.998f);
			}

			const float textX = boxX + 18.0f;
			const float availW = menuX + menuW - 12.0f - textX;
			std::string text = field.label;
			if (!field.description.empty()) {
				text += " - " + field.description;
			}
			const u32 textColor = isSelected ? ScreenManager::colorWhite() : ScreenManager::colorText();
			drawRichText(textX, itemY + 4.0f, 0.996f, 0.4f, 0.4f, textColor,
			             getTruncatedRichText(text, availW, 0.4f, 0.4f));
			itemY += rh;
			continue;
		}

		float labelX = menuX + 10.0f;
		const float maxLabelW = menuW - 20.0f - (field.required ? 10.0f : 0.0f);
		const std::string truncLabel = getTruncatedRichText(field.label, maxLabelW, 0.36f, 0.36f);
		drawRichText(labelX, itemY, 0.996f, 0.36f, 0.36f, ScreenManager::colorText(), truncLabel);
		labelX += measureRichText(truncLabel, 0.36f, 0.36f);
		if (field.required) {
			drawText(labelX + 2.0f, itemY, 0.996f, 0.36f, 0.36f, ScreenManager::colorError(), "*");
			labelX += 8.0f;
		}
		if (!field.description.empty()) {
			const float descX = labelX + 6.0f;
			const float descW = menuX + menuW - 10.0f - descX;
			if (descW > 20.0f) {
				drawRichText(descX, itemY + 1.0f, 0.996f, 0.32f, 0.32f, ScreenManager::colorTextMuted(),
				             getTruncatedRichText(field.description, descW, 0.32f, 0.32f));
			}
		}

		const float boxX = menuX + 8.0f;
		const float boxY = itemY + 12.0f;
		const float boxW = menuW - 16.0f;
		const float boxH = 18.0f;
		if (isSelected) {
			drawRoundedRect(boxX, boxY, 0.995f, boxW, boxH, 4.0f, ScreenManager::colorSelection());
		} else {
			drawRoundedRect(boxX, boxY, 0.994f, boxW, boxH, 4.0f, ScreenManager::colorSeparator());
			drawRoundedRect(boxX + 1.0f, boxY + 1.0f, 0.995f, boxW - 2.0f, boxH - 2.0f, 3.0f,
			                ScreenManager::colorBackgroundDark());
		}

		const bool isTextInput = field.control.type == Discord::ComponentType::TEXT_INPUT;
		const bool hasValue = isTextInput ? !field.value.empty() : !field.control.chosenLabel.empty();
		std::string displayValue;
		if (isTextInput) {
			displayValue = hasValue ? field.value : field.placeholder;
			std::replace(displayValue.begin(), displayValue.end(), '\n', ' ');
			std::replace(displayValue.begin(), displayValue.end(), '\r', ' ');
		} else {
			displayValue = hasValue
			                   ? field.control.chosenLabel
			                   : (!field.placeholder.empty() ? field.placeholder : TR("message.select_placeholder"));
		}

		const u32 valColor = isSelected ? (hasValue ? ScreenManager::colorWhite() : dimmed(ScreenManager::colorWhite()))
		                                : (hasValue ? ScreenManager::colorText() : ScreenManager::colorTextMuted());
		const float textLimit = boxW - (isTextInput ? 12.0f : 22.0f);
		drawRichText(boxX + 6.0f, boxY + 3.0f, 0.996f, 0.38f, 0.38f, valColor,
		             getTruncatedRichText(displayValue, textLimit, 0.38f, 0.38f));

		if (!isTextInput) {
			const float arrowX = boxX + boxW - 12.0f;
			const float arrowY = boxY + 7.0f;
			const u32 arrowColor = isSelected ? ScreenManager::colorWhite() : ScreenManager::colorTextMuted();
			C2D_DrawTriangle(arrowX, arrowY, arrowColor, arrowX + 6.0f, arrowY, arrowColor, arrowX + 3.0f,
			                 arrowY + 4.0f, arrowColor, 0.996f);
		}

		itemY += rh;
	}
}

void MessageScreen::renderSelectPicker() {
	if (!picker.open) {
		return;
	}

	drawOverlay(0.98f);

	const int optionCount = (int)picker.options.size();
	const int rows = optionCount + (picker.multi ? 1 : 0);
	const int visible = std::min(rows, PICKER_ROWS);
	const float menuW = 320.0f;
	const float menuH = visible * PICKER_ROW_H + (rows > visible ? 21.0f : 9.0f);
	const float menuX = (400.0f - menuW) / 2.0f;
	const float menuY = (240.0f - menuH) / 2.0f;

	drawPopupBackground(menuX, menuY, menuW, menuH, 0.99f);

	for (int i = 0; i < visible; i++) {
		const int row = picker.first + i;
		const float itemY = menuY + 6.0f + i * PICKER_ROW_H;
		const bool isSelected = row == picker.cursor;
		const u32 color = isSelected ? ScreenManager::colorWhite() : ScreenManager::colorText();

		drawPopupMenuItem(menuX + 5.0f, itemY, menuW - 10.0f, PICKER_ROW_H - 3.0f, 0.995f, isSelected,
		                  ScreenManager::colorSelection());

		if (row == optionCount) {
			drawCenteredRichText(itemY + 4.0f, 0.996f, 0.5f, 0.5f, color, TR("common.confirm"), 400.0f);
			continue;
		}

		const Discord::SelectOption &option = picker.options[row];
		float textX = menuX + 12.0f;
		if (picker.multi) {
			const bool chosen =
			    std::find(picker.chosen.begin(), picker.chosen.end(), option.value) != picker.chosen.end();
			const float boxY = itemY + 5.0f;
			const u32 borderColor = isSelected
			                            ? ScreenManager::colorWhite()
			                            : (chosen ? ScreenManager::colorAccent() : ScreenManager::colorTextMuted());
			const u32 fillColor = chosen ? ScreenManager::colorAccent() : ScreenManager::colorBackgroundDark();
			C2D_DrawRectSolid(textX, boxY, 0.996f, 12.0f, 12.0f, borderColor);
			C2D_DrawRectSolid(textX + 1.0f, boxY + 1.0f, 0.997f, 10.0f, 10.0f, fillColor);
			if (chosen) {
				const u32 checkColor = ScreenManager::colorWhite();
				C2D_DrawLine(textX + 2.5f, boxY + 6.0f, checkColor, textX + 5.0f, boxY + 8.5f, checkColor, 1.6f,
				             0.998f);
				C2D_DrawLine(textX + 4.5f, boxY + 8.5f, checkColor, textX + 9.5f, boxY + 3.5f, checkColor, 1.6f,
				             0.998f);
			}
			textX += 18.0f;
		}
		if (hasEmoji(option.emoji)) {
			drawEmojiGlyph(option.emoji, textX, itemY + 3.0f, 16.0f, 0.996f);
			textX += 20.0f;
		}

		const float textW = menuX + menuW - 12.0f - textX;
		const bool hasDescription = !option.description.empty();
		drawRichText(textX, itemY + (hasDescription ? 1.0f : 5.0f), 0.996f, 0.42f, 0.42f, color,
		             getTruncatedRichText(option.label, textW, 0.42f, 0.42f));
		if (hasDescription) {
			drawRichText(textX, itemY + 12.0f, 0.996f, 0.32f, 0.32f,
			             isSelected ? ScreenManager::colorWhite() : ScreenManager::colorTextMuted(),
			             getTruncatedRichText(option.description, textW, 0.32f, 0.32f));
		}
	}

	if (rows > visible) {
		const std::string position = std::to_string(picker.cursor + 1) + "/" + std::to_string(rows);
		drawText(menuX + menuW - 12.0f - measureText(position, 0.32f, 0.32f), menuY + menuH - 14.0f, 0.996f, 0.32f,
		         0.32f, ScreenManager::colorTextMuted(), position);
	}
}

void MessageScreen::renderLinkPopup() {
	if (linkPopupUrl.empty()) {
		return;
	}

	drawOverlay(0.98f);

	const float menuW = 340.0f;
	const float lineH = 13.0f;
	std::vector<std::string> lines = MessageUtils::wrapText(linkPopupUrl, menuW - 20.0f, 0.4f);
	if (lines.size() > 12) {
		lines.resize(12);
	}

	const float menuH = lines.size() * lineH + 20.0f;
	const float menuX = (400.0f - menuW) / 2.0f;
	const float menuY = (240.0f - menuH) / 2.0f;
	drawPopupBackground(menuX, menuY, menuW, menuH, 0.99f);

	float textY = menuY + 10.0f;
	for (const auto &line : lines) {
		drawText(menuX + 10.0f, textY, 0.996f, 0.4f, 0.4f, ScreenManager::colorText(), line);
		textY += lineH;
	}
}

float MessageScreen::drawReactions(const Discord::Message &msg, float x, float y, bool isSelected) {
	if (msg.reactions.empty()) {
		return y;
	}

	float reactionX = x;
	float rowHeight = 21.0f;
	float gap = 4.0f;
	float newY = y + 3.0f;

	for (const auto &react : msg.reactions) {
		std::string countStr = std::to_string(react.count);
		float countW = UI::measureText(countStr, 0.4f, 0.4f);
		float emojiW = 18.0f;
		float boxW = emojiW + countW + 10.0f;

		if (reactionX + boxW > x + 320.0f) {
			reactionX = x;
			newY += rowHeight + gap;
		}

		u32 boxBg = react.me ? ScreenManager::colorReactionMe() : ScreenManager::colorReaction();

		if (isSelected) {
			u8 r, g, b;
			r = (boxBg >> 0) & 0xFF;
			g = (boxBg >> 8) & 0xFF;
			b = (boxBg >> 16) & 0xFF;
			boxBg = C2D_Color32(std::min(r + 20, 255), std::min(g + 20, 255), std::min(b + 20, 255), 255);
		}

		if (react.me) {
			drawRoundedRect(reactionX, newY, 0.45f, boxW, rowHeight, 6.0f, ScreenManager::colorSelection());
			drawRoundedRect(reactionX + 1.0f, newY + 1.0f, 0.46f, boxW - 2.0f, rowHeight - 2.0f, 5.0f, boxBg);
		} else {
			drawRoundedRect(reactionX, newY, 0.45f, boxW, rowHeight, 6.0f, boxBg);
		}

		float emojiX = reactionX + 4.0f;
		float emojiY = newY + 2.0f;

		if (!drawEmojiGlyph(react.emoji, emojiX, emojiY, 16.0f, 0.47f)) {
			if (!react.emoji.id.empty()) {
				drawText(emojiX, emojiY + 2.0f, 0.47f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), "?");
			} else {
				drawText(emojiX, emojiY + 2.0f, 0.47f, 0.5f, 0.5f, ScreenManager::colorText(), react.emoji.name);
			}
		}

		drawText(reactionX + 18.0f + 6.0f, newY + 5.0f, 0.47f, 0.4f, 0.4f,
		         react.me ? ScreenManager::colorText() : ScreenManager::colorTextMuted(), countStr);

		reactionX += boxW + gap;
	}

	return newY + rowHeight + 4.0f;
}

float MessageScreen::drawMessage(const Discord::Message &msg, float y, float maxWidth, bool isSelected, bool showHeader,
                                 bool prevGroupedHighlight, bool nextGroupedHighlight,
                                 const MessageRenderCache *renderCache) {
	float height = renderCache ? renderCache->height : calculateMessageHeight(msg, showHeader);
	float topMargin = showHeader ? 4.0f : 0.0f;
	const float textOffsetX = 42.0f;

	if (isForumView) {
		return drawForumMessage(msg, y, isSelected);
	}

	bool isMentioned = (renderCache && renderCache->mentionState >= 0)
	                       ? renderCache->mentionState == 1
	                       : Discord::DiscordClient::getInstance().isUserMentioned(msg);

	if (isMentioned || msg.isEphemeral()) {
		float highlightY = y + topMargin;
		float highlightH = height - topMargin;
		u32 highlightBg = messageHighlight(msg.isEphemeral(), isSelected);
		u32 highlightBorder = msg.isEphemeral() ? C2D_Color32(88, 101, 242, 255) : C2D_Color32(250, 166, 26, 255);

		drawRoundedRect(4.0f, highlightY, 0.1f, 392.0f, highlightH, 6.0f, highlightBg);
		C2D_DrawRectSolid(4.0f, highlightY, 0.1f, 6.0f, highlightH, highlightBg);

		if (prevGroupedHighlight) {
			C2D_DrawRectSolid(390.0f, highlightY, 0.1f, 6.0f, 6.0f, highlightBg);
		}
		if (nextGroupedHighlight) {
			C2D_DrawRectSolid(390.0f, highlightY + highlightH - 6.0f, 0.1f, 6.0f, 6.0f, highlightBg);
		}

		C2D_DrawRectSolid(4.0f, highlightY, 0.11f, 2.0f, highlightH, highlightBorder);
	} else if (isSelected) {
		float highlightY = y + topMargin;
		float highlightH = height - topMargin;
		drawRoundedRect(4.0f, highlightY, 0.1f, 392.0f, highlightH, 6.0f, ScreenManager::colorBackgroundLight());
	}

	if (highlightTimer > 0 && msg.id == highlightedMessageId) {
		float highlightY = y + topMargin;
		float highlightH = height - topMargin;
		u8 alpha = static_cast<u8>(std::min(90, highlightTimer));
		u32 flashCol = (ScreenManager::colorSelection() & 0x00FFFFFFu) | (static_cast<u32>(alpha) << 24);
		drawRoundedRect(4.0f, highlightY, 0.105f, 392.0f, highlightH, 6.0f, flashCol);
	}

	for (const auto &react : msg.reactions) {
		if (!react.emoji.id.empty()) {
			EmojiManager::getInstance().prefetchEmoji(react.emoji.id, react.emoji.animated);
		}
	}

	if (!msg.showsContent()) {
		drawSystemMessage(msg, y, topMargin, height, isSelected);
		float reactionsY = y + topMargin + (msg.hasPollResult ? 50.0f : 18.0f);
		drawReactions(msg, textOffsetX, reactionsY, isSelected);
		return height;
	}

	float contentY = y + topMargin + 1.0f;
	contentY = drawReplyPreview(msg, textOffsetX, contentY);
	contentY = drawCommandLine(msg, textOffsetX, contentY);

	float avatarTopY = contentY;
	contentY = drawAuthorHeader(msg, textOffsetX, contentY, showHeader, renderCache);

	float forwardedBarStartY = contentY;
	contentY = drawForwardHeader(msg, textOffsetX, contentY);

	if (!showHeader && isSelected) {
		std::string time = MessageUtils::formatTimeOnly(msg.timestamp);
		drawText(10.0f, contentY + 2.0f, 0.5f, 0.35f, 0.35f, ScreenManager::colorTextMuted(), time);
	}

	contentY = drawMessageContent(msg, textOffsetX, contentY, renderCache);

	if (msg.hasPoll) {
		contentY = drawPoll(msg, textOffsetX, contentY, 400.0f - textOffsetX - 10.0f, isSelected, renderCache);
		contentY += 6.0f;
	}

	if (!msg.embeds.empty()) {
		for (size_t ei = 0; ei < msg.embeds.size(); ei++) {
			const auto &embed = msg.embeds[ei];
			const EmbedRenderCache *eCache =
			    (renderCache && ei < renderCache->embeds.size()) ? &renderCache->embeds[ei] : nullptr;
			contentY += renderEmbed(embed, textOffsetX, contentY, 400.0f - textOffsetX - 10.0f, eCache);
			contentY += 6.0f;
		}
	}

	float attachmentMaxWidth = 400.0f - textOffsetX - 10.0f;
	contentY = drawAttachments(msg, textOffsetX, contentY, attachmentMaxWidth);
	contentY = drawStickers(msg, textOffsetX, contentY, attachmentMaxWidth);

	if (!msg.blocks.empty()) {
		BlockPass pass{msg, renderCache, nullptr, true, isSelected, revealedSpoilers.count(msg.id) > 0};
		contentY = layoutBlocks(msg.blocks, textOffsetX, contentY + 2.0f, BLOCK_WIDTH, pass) + 2.0f;
	}

	if (msg.isForwarded) {
		float barX = 38.0f;
		float barW = 2.0f;
		float barH = contentY - forwardedBarStartY;
		C2D_DrawRectSolid(barX, forwardedBarStartY, 0.45f, barW, barH, ScreenManager::colorTextMuted());
	}

	if (msg.isEphemeral()) {
		drawRichText(textOffsetX, contentY, 0.5f, 0.35f, 0.35f, ScreenManager::colorTextMuted(),
		             TR("message.ephemeral"));
		contentY += EPHEMERAL_NOTE_H;
	}

	contentY = drawReactions(msg, textOffsetX, contentY, isSelected);

	if (showHeader) {
		if (contentY < avatarTopY + 28.0f) {
			contentY = avatarTopY + 28.0f;
		}
	}

	return height;
}

void MessageScreen::renderTop(C3D_RenderTarget *target) {
	C2D_TargetClear(target, ScreenManager::colorBackground());
	C2D_SceneBegin(target);

	const float SCREEN_HEIGHT = 240.0f;

	if (isLoading) {
		drawCenteredRichText(110.0f, 0.5f, 0.6f, 0.6f, ScreenManager::colorTextMuted(),
		                     Core::I18n::getInstance().get("common.loading"), 400.0f);
		return;
	}

	std::lock_guard<std::recursive_mutex> clientLock(Discord::DiscordClient::getInstance().getMutex());
	std::lock_guard<std::recursive_mutex> lock(messageMutex);

	if (isHiddenChannel) {
		drawCenteredRichText(110.0f, 0.5f, 0.6f, 0.6f, ScreenManager::colorTextMuted(),
		                     Core::I18n::getInstance().get("message.no_view_permission"), 400.0f);
		return;
	}

	if (this->messages.empty() && !isLoading) {
		drawCenteredRichText(110.0f, 0.5f, 0.6f, 0.6f, ScreenManager::colorTextMuted(),
		                     Core::I18n::getInstance().get("message.no_messages"), 400.0f);
		return;
	}

	if (isFetchingHistory) {
		drawCenteredRichText(5.0f, 0.55f, 0.4f, 0.4f, ScreenManager::colorTextMuted(),
		                     Core::I18n::getInstance().get("message.loading_history"), 400.0f);
	}

	float yOffset = std::max(0.0f, SCREEN_HEIGHT - totalContentHeight);

	float yStart = -currentScrollY + yOffset;
	const float MARGIN = 10.0f;
	const float TOP_MARGIN = 30.0f;

	auto highlightedAt = [&](size_t idx) {
		MessageRenderCache &rc = renderCaches[idx];
		if (rc.mentionState < 0) {
			rc.mentionState = Discord::DiscordClient::getInstance().isUserMentioned(messages[idx]) ? 1 : 0;
		}
		return rc.mentionState == 1 || messages[idx].isEphemeral();
	};
	auto isHighlighted = [](const Discord::Message &msg) {
		return msg.isEphemeral() || Discord::DiscordClient::getInstance().isUserMentioned(msg);
	};

	for (size_t i = 0; i < messages.size(); i++) {
		if (i >= messagePositions.size() || i >= messageHeights.size()) {
			break;
		}

		float msgY = yStart + messagePositions[i];
		float msgH = messageHeights[i];

		if (msgY + msgH < -TOP_MARGIN || msgY > SCREEN_HEIGHT + MARGIN) {
			continue;
		}

		bool showDateSeparator = false;
		std::string currDate = "";
		bool showHeader = true;
		const MessageRenderCache *renderCache = (i < renderCaches.size()) ? &renderCaches[i] : nullptr;

		if (renderCache) {
			showDateSeparator = renderCache->showDateSeparator;
			currDate = renderCache->dateString;
			showHeader = renderCache->showHeader;
		} else {
			showHeader = (i == 0) || !MessageUtils::canGroupWithPrevious(messages[i], messages[i - 1]);
			if (i == 0) {
				showDateSeparator = true;
				currDate = MessageUtils::getLocalDateString(this->messages[i].timestamp);
			} else if (this->messages[i].timestamp != TR("message.status.sending")) {
				currDate = MessageUtils::getLocalDateString(this->messages[i].timestamp);
				std::string prevDate = MessageUtils::getLocalDateString(this->messages[i - 1].timestamp);
				if (currDate != prevDate) {
					showDateSeparator = true;
				}
			}
			if (showDateSeparator) {
				showHeader = true;
			}
		}

		float dateY = msgY - 20.0f;

		float renderTopY = showDateSeparator ? dateY : msgY;
		float renderBottomY = msgY + msgH;

		const float MARGIN = 10.0f;

		const float TOP_MARGIN = showDateSeparator ? 30.0f : MARGIN;

		if (renderBottomY < -TOP_MARGIN || renderTopY > SCREEN_HEIGHT + MARGIN) {
			continue;
		}

		if (showDateSeparator) {
			if (dateY > -30.0f && dateY < SCREEN_HEIGHT) {
				float lineY = dateY + 7.0f;
				u32 lineColor = C2D_Color32(80, 80, 85, 255);
				C2D_DrawRectSolid(10.0f, lineY, 0.7f, 130.0f, 1.0f, lineColor);
				C2D_DrawRectSolid(260.0f, lineY, 0.7f, 130.0f, 1.0f, lineColor);

				float dateW = UI::measureText(currDate, 0.4f, 0.4f);
				float dateX = (400.0f - dateW) / 2.0f;
				drawText(dateX, dateY, 0.7f, 0.4f, 0.4f, ScreenManager::colorTextMuted(), currDate);
			}
		}

		bool isSelected = (i == (size_t)selectedIndex);

		bool prevGroupedHighlight = false;
		bool nextGroupedHighlight = false;
		if (renderCache) {
			highlightedAt(i);
			if (!showHeader && i > 0) {
				prevGroupedHighlight = highlightedAt(i - 1);
			}

			if (i + 1 < renderCaches.size()) {
				bool nextShowHeader = !renderCaches[i + 1].canGroupWithPrev;
				if (!nextShowHeader && !renderCaches[i + 1].dateString.empty() &&
				    currDate != renderCaches[i + 1].dateString) {
					nextShowHeader = true;
				}
				if (!nextShowHeader) {
					nextGroupedHighlight = highlightedAt(i + 1);
				}
			}
		} else {
			if (!showHeader && i > 0) {
				prevGroupedHighlight = isHighlighted(messages[i - 1]);
			}

			if (i + 1 < messages.size()) {
				bool nextShowHeader = !MessageUtils::canGroupWithPrevious(messages[i + 1], messages[i]);
				if (!nextShowHeader && messages[i + 1].timestamp != TR("message.status.sending")) {
					if (currDate != MessageUtils::getLocalDateString(messages[i + 1].timestamp)) {
						nextShowHeader = true;
					}
				}
				if (!nextShowHeader) {
					nextGroupedHighlight = isHighlighted(messages[i + 1]);
				}
			}
		}

		drawMessage(this->messages[i], msgY, 400.0f, isSelected, showHeader, prevGroupedHighlight, nextGroupedHighlight,
		            renderCache);
	}

	if (showNewMessageIndicator) {
		float indicatorY = 205.0f;
		float indicatorW = 130.0f;
		float indicatorH = 22.0f;
		float indicatorX = (400.0f - indicatorW) / 2.0f;

		drawRoundedRect(indicatorX, indicatorY, 0.65f, indicatorW, indicatorH, 11.0f, ScreenManager::colorSelection());
		std::string text = TR("message.new_indicator");
		if (newMessageCount > 0) {
			text = Core::I18n::format(TR("message.new_indicator_count"), std::to_string(newMessageCount));
		}
		drawCenteredRichText(indicatorY + 5.0f, 0.66f, 0.4f, 0.4f, ScreenManager::colorWhite(), text, 400.0f);
	}

	if (isMenuOpen) {
		renderMenu();
	}
	if (modalOpen && !picker.open) {
		renderModal();
	}
	renderSelectPicker();
	renderLinkPopup();
}

MessageScreen::BottomLayout MessageScreen::computeBottomLayout(bool hasTyping, bool emojiOpen) const {
	BottomLayout l;
	constexpr float marginX = 8.0f;
	constexpr float btnGap = 6.0f;
	constexpr float barY = 204.0f;
	constexpr float barH = 28.0f;
	constexpr float barBottom = barY + barH;
	constexpr float scrollSize = 26.0f;

	auto draftIt = channelDrafts.find(channelId);
	bool hasDraft = draftIt != channelDrafts.end() && !draftIt->second.empty();
	const std::string emptyDraft;
	const std::string &draft = hasDraft ? draftIt->second : emptyDraft;

	l.showInputBar = !isForumView;
	l.showReplyBar = l.showInputBar && canSendCached && isReplying();
	l.showEmojiToggle = l.showInputBar && canSendCached;
	l.showSendBtn = l.showInputBar && canSendCached && hasDraft;
	l.showCallBtn = isCallableChannel() && !isCallActive();
	l.showVoiceControls = VoiceControls::visible();

	const float maxScroll = std::max(0.0f, totalContentHeight - 240.0f);
	l.showScrollBtn = viewingHistory || (targetScrollY < maxScroll - 10.0f);

	l.scrollSize = scrollSize;
	l.inputX = marginX;

	if (l.showSendBtn) {
		l.sendW = barH;
		l.sendH = barH;
		l.sendX = BOTTOM_SCREEN_WIDTH - marginX - l.sendW;
		l.sendY = barY;
		l.inputW = l.sendX - btnGap - l.inputX;
	} else {
		l.inputW = BOTTOM_SCREEN_WIDTH - marginX * 2.0f;
	}

	float baseTextMaxW = std::max(40.0f, l.inputW - 10.0f - (l.showEmojiToggle ? 28.0f + 2.0f : 10.0f));
	bool overflows = hasDraft && draftOverflowsSingleLine(draft, baseTextMaxW, COMPOSER_TEXT_SCALE);
	l.showExpandBtn = l.showInputBar && canSendCached && !emojiOpen && overflows;
	l.expanded = l.showExpandBtn && composerExpanded;

	if (l.expanded) {
		float rightColW = l.showEmojiToggle ? 28.0f : 26.0f;
		l.textMaxW = std::max(40.0f, l.inputW - 10.0f - rightColW - 4.0f);
		l.wrappedDraftLines = wrapDraftRichText(draft, l.textMaxW, COMPOSER_TEXT_SCALE, COMPOSER_MAX_LINES);
		int lineCount = std::max(2, (int)l.wrappedDraftLines.size());
		l.inputH = std::max(COMPOSER_EXPANDED_MIN_H, lineCount * COMPOSER_LINE_H + COMPOSER_PAD_Y * 2.0f);
		l.inputY = barBottom - l.inputH;

		l.expandW = 28.0f;
		l.expandH = 24.0f;
		l.expandX = l.inputX + l.inputW - l.expandW;
		l.expandY = l.inputY + 2.0f;

		if (l.showEmojiToggle) {
			l.emojiW = 28.0f;
			l.emojiH = barH;
			l.emojiX = l.inputX + l.inputW - l.emojiW;
			l.emojiY = barY;
		}
	} else {
		l.inputH = barH;
		l.inputY = barY;

		if (l.showEmojiToggle) {
			l.emojiW = 28.0f;
			l.emojiH = barH;
			l.emojiX = l.inputX + l.inputW - l.emojiW;
			l.emojiY = barY;
		}
		if (l.showExpandBtn) {
			l.expandW = 22.0f;
			l.expandH = barH;
			l.expandX = (l.showEmojiToggle ? l.emojiX : (l.inputX + l.inputW)) - l.expandW;
			l.expandY = barY;
		}
		float textRight = l.showExpandBtn ? l.expandX : (l.showEmojiToggle ? l.emojiX : (l.inputX + l.inputW - 8.0f));
		l.textMaxW = std::max(40.0f, textRight - (l.inputX + 10.0f) - 2.0f);
	}

	if (l.showReplyBar) {
		l.replyH = 22.0f;
		l.replyY = l.inputY - l.replyH - 4.0f;
		l.replyX = marginX;
		l.replyW = BOTTOM_SCREEN_WIDTH - marginX * 2.0f;
		l.replyCancelW = 24.0f;
		l.replyCancelH = l.replyH;
		l.replyCancelX = l.replyX + l.replyW - l.replyCancelW;
		l.replyCancelY = l.replyY;
	}

	if (l.showCallBtn) {
		l.callSize = 26.0f;
		l.callX = BOTTOM_SCREEN_WIDTH - marginX - l.callSize;
		l.callY = 3.0f;
	}

	float composerTop = l.showReplyBar ? l.replyY : l.inputY;

	l.voiceX = BOTTOM_SCREEN_WIDTH - VoiceControls::WIDTH - marginX;
	l.voiceY = l.showInputBar ? (composerTop - 6.0f - VoiceControls::BUTTON_SIZE)
	                          : (BOTTOM_SCREEN_HEIGHT - VoiceControls::BUTTON_SIZE - 10.0f);

	if (l.showVoiceControls) {
		l.scrollX = l.voiceX - 8.0f - scrollSize;
		l.scrollY = l.voiceY + 2.0f;
	} else if (l.showInputBar) {
		l.scrollX = BOTTOM_SCREEN_WIDTH - marginX - scrollSize;
		l.scrollY = composerTop - 6.0f - scrollSize;
	} else {
		l.scrollX = BOTTOM_SCREEN_WIDTH - marginX - scrollSize;
		l.scrollY = 204.0f;
	}

	l.typingY = composerTop - 14.0f;
	l.footerTop = l.showVoiceControls ? (l.voiceY - 6.0f)
	              : hasTyping         ? (l.typingY - 2.0f)
	              : l.showInputBar    ? (composerTop - 6.0f)
	                                  : 232.0f;
	return l;
}

void MessageScreen::renderBottom(C3D_RenderTarget *target) {
	C2D_DrawRectSolid(0, 0, 0.0f, 320, 240, ScreenManager::colorBackgroundDark());

	if (bottomMode == BottomScreenMode::EMOJI_PICKER) {
		std::lock_guard<std::recursive_mutex> lock(messageMutex);
		bool reactionMode = (emojiPicker->getMode() == EmojiPicker::Mode::REACTION);
		const Discord::Message *activeMsg = nullptr;
		if (reactionMode && selectedIndex >= 0 && selectedIndex < (int)messages.size()) {
			activeMsg = &messages[selectedIndex];
		}
		emojiPicker->render(target, activeMsg);
		if (!reactionMode) {
			renderComposerBar(computeBottomLayout(false, true), canSendCached, true);
		}
		return;
	}

	auto typingUsers = Discord::DiscordClient::getInstance().getTypingUsers(channelId);
	BottomLayout layout = computeBottomLayout(!typingUsers.empty());

	float headerX = 35.0f;

	std::string iconPath;
	if (!rulesChannelId.empty() && channelId == rulesChannelId) {
		iconPath = "romfs:/discord-icons/bookcheck.png";
	} else if (channelType == 5) {
		iconPath = "romfs:/discord-icons/announcement.png";
	} else if (channelType == 10 || channelType == 11 || channelType == 12 || channelType == 1 || channelType == 3 ||
	           channelType == 2 || channelType == 13) {
		iconPath = "romfs:/discord-icons/chat.png";
	} else {
		iconPath = "romfs:/discord-icons/text.png";
	}

	C3D_Tex *icon = nullptr;
	bool isAvatar = false;

	if (channelType == 1 || channelType == 3) {
		if (channelType == 3 && !groupIconHash.empty()) {
			icon = Discord::AvatarCache::getInstance().getChannelIcon(channelId, groupIconHash);
		} else if (channelType == 1 && !dmRecipientId.empty()) {
			icon = Discord::AvatarCache::getInstance().getAvatar(dmRecipientId, dmRecipientAvatar,
			                                                     dmRecipientDiscriminator);
		}
		if (icon) {
			isAvatar = true;
		}
	}

	if (!icon) {
		icon = UI::ImageManager::getInstance().getLocalImage(iconPath);
	}

	if (icon) {
		float iconSize = 16.0f;
		Tex3DS_SubTexture subtex = {(u16)icon->width, (u16)icon->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image img = {icon, &subtex};

		C2D_ImageTint *tintPtr = nullptr;
		C2D_ImageTint tint;
		if (!isAvatar) {
			C2D_PlainImageTint(&tint, ScreenManager::colorText(), 1.0f);
			tintPtr = &tint;
		}

		C2D_DrawImageAt(img, 35.0f, 10.0f, 0.51f, tintPtr, iconSize / icon->width, iconSize / icon->height);
		if (channelType == 1 && !dmRecipientId.empty()) {
			Discord::UserPresence presence = Discord::DiscordClient::getInstance().getUserPresence(dmRecipientId);
			C3D_Tex *statTex = UI::ImageManager::getInstance().getLocalImage(dmStatusIconPath(presence));
			if (statTex) {
				float badgeCX = 35.0f + iconSize - 1.5f;
				float badgeCY = 10.0f + iconSize - 1.5f;
				float sSize = 6.5f;
				drawCircle(badgeCX, badgeCY, 0.52f, 4.0f, ScreenManager::colorBackgroundDark());
				Tex3DS_SubTexture sSub = {(u16)statTex->width, (u16)statTex->height, 0.0f, 1.0f, 1.0f, 0.0f};
				C2D_Image sImg = {statTex, &sSub};
				C2D_DrawImageAt(sImg, badgeCX - sSize / 2.0f, badgeCY - sSize / 2.0f, 0.53f, nullptr,
				                sSize / statTex->width, sSize / statTex->height);
			}
		}
		headerX = 35.0f + iconSize + 5.0f;
	} else {
		drawText(35.0f, 10.0f, 0.5f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), "#");
		headerX = 50.0f;
	}

	drawRichText(headerX, 10.0f, 0.5f, 0.55f, 0.55f, ScreenManager::colorText(), truncatedChannelName);

	C2D_DrawRectSolid(10, 32, 0.5f, 320 - 20, 1, ScreenManager::colorSeparator());

	std::vector<Discord::VoiceParticipant> participants = callParticipants();
	if (isCallActive() || !participants.empty()) {
		renderCallParticipants(40.0f, participants, layout.showVoiceControls ? 3 : 4);
	} else if (channelType == 1) {
		renderDmProfile(40.0f, layout.footerTop);
	} else {
		std::string displayTopic =
		    channelTopic.empty() ? Core::I18n::getInstance().get("common.no_topic") : channelTopic;

		float topicY = 40.0f;

		auto topicLayout = UI::MarkdownRenderer::get(displayTopic, 300.0f, 0.4f, 13.0f / 0.4f);
		float contentHeight = 15.0f + UI::MarkdownRenderer::heightOf(*topicLayout, -1);
		float viewHeight = std::max(0.0f, layout.footerTop - 40.0f);
		float maxScroll = std::max(0.0f, contentHeight - viewHeight);
		bottomScrollY = std::clamp(bottomScrollY, 0.0f, maxScroll);
		UI::drawScrollbar(maxScroll, bottomScrollY, 40.0f, viewHeight);

		topicY -= bottomScrollY;

		drawText(10.0f, topicY, 0.4f, 0.45f, 0.45f, ScreenManager::colorSelection(),
		         Core::I18n::getInstance().get("message.topic"));
		topicY += 15.0f;

		UI::MarkdownRenderer::draw(*topicLayout, 10.0f, topicY, 0.4f, ScreenManager::colorText(), -1);
		topicY += UI::MarkdownRenderer::heightOf(*topicLayout, -1);
	}

	C2D_DrawRectSolid(0, 0, 0.45f, 320, 33, ScreenManager::colorBackgroundDark());
	C2D_DrawRectSolid(0, layout.footerTop, 0.45f, 320, BOTTOM_SCREEN_HEIGHT - layout.footerTop,
	                  ScreenManager::colorBackgroundDark());

	if (--canSendRecheck <= 0) {
		canSendCached = Discord::DiscordClient::getInstance().canSendMessage(channelId);
		canSendRecheck = 60;
	}
	bool canSend = canSendCached;

	if (!typingUsers.empty()) {
		std::string typingText;
		if (typingUsers.size() == 1) {
			typingText = typingUsers[0].displayName + " " + TR("common.is_typing");
		} else if (typingUsers.size() <= 3) {
			for (size_t i = 0; i < typingUsers.size(); i++) {
				typingText += typingUsers[i].displayName;
				if (i < typingUsers.size() - 1) {
					typingText += ", ";
				}
			}
			typingText += " " + TR("common.are_typing");
		} else {
			typingText = TR("common.several_users_typing");
		}

		float typingRight = layout.showVoiceControls ? layout.voiceX
		                    : layout.showScrollBtn   ? layout.scrollX
		                                             : 310.0f;
		float maxTypingW = std::max(40.0f, typingRight - 18.0f);
		drawRichText(10.0f, layout.typingY, 0.55f, 0.36f, 0.36f, ScreenManager::colorSelection(),
		             getTruncatedRichText(typingText, maxTypingW, 0.36f, 0.36f));
	}

	renderComposerBar(layout, canSend, false);

	if (layout.showScrollBtn) {
		float r = layout.scrollSize / 2.0f;
		float centerX = layout.scrollX + r;
		float centerY = layout.scrollY + r;
		drawRoundedRect(layout.scrollX, layout.scrollY, 0.54f, layout.scrollSize, layout.scrollSize, r,
		                ScreenManager::colorBackgroundLight());
		C2D_DrawTriangle(centerX - 5.5f, centerY - 2.5f, ScreenManager::colorText(), centerX + 5.5f, centerY - 2.5f,
		                 ScreenManager::colorText(), centerX, centerY + 3.5f, ScreenManager::colorText(), 0.55f);
		C2D_DrawRectSolid(centerX - 5.5f, centerY + 4.5f, 0.55f, 11.0f, 1.5f, ScreenManager::colorText());
	}

	renderHeaderCallButton(layout);
	if (layout.showVoiceControls) {
		VoiceControls::draw(layout.voiceX, layout.voiceY);
	}

	if (VoicePopup::getInstance().isOpen()) {
		VoicePopup::getInstance().render();
	}
}

void MessageScreen::fetchOlderMessages() {
	if (this->messages.empty()) {
		isFetchingHistory = false;
		return;
	}

	std::string beforeId = this->messages.front().id;
	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();

	client.fetchMessagesBeforeAsync(
	    channelId, beforeId, 25, [this, token = aliveToken](const std::vector<Discord::Message> &olderMessages) {
		    if (!*token) {
			    return;
		    }
		    if (!olderMessages.empty()) {
			    std::vector<Discord::Message> reversed = olderMessages;
			    std::reverse(reversed.begin(), reversed.end());

			    float oldTotalHeight = totalContentHeight;
			    size_t addedCount = 0;

			    {
				    std::lock_guard<std::recursive_mutex> lock(messageMutex);
				    if (!*token) {
					    return;
				    }
				    this->messages.insert(this->messages.begin(), reversed.begin(), reversed.end());
				    selectedIndex += reversed.size();
				    addedCount = reversed.size();
				    rebuildLayoutCache();

				    float heightDiff = totalContentHeight - oldTotalHeight;
				    currentScrollY += heightDiff;
				    targetScrollY += heightDiff;
				    Logger::log("Loaded %d older messages async, adjusted scroll by %.2f", addedCount, heightDiff);
			    }
		    } else {

			    hasMoreHistory = false;
			    Logger::log("End of history reached for channel %s", channelId.c_str());
		    }

		    isFetchingHistory = false;
	    });
}

void MessageScreen::fetchNewerMessages() {
	std::string afterId = getLatestRealMessageId();
	if (afterId.empty()) {
		isFetchingNewer = false;
		viewingHistory = false;
		return;
	}

	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	client.fetchMessagesAfterAsync(
	    channelId, afterId, 25, [this, token = aliveToken](const std::vector<Discord::Message> &fetched) {
		    std::lock_guard<std::recursive_mutex> lock(messageMutex);
		    if (!*token) {
			    return;
		    }
		    if (!fetched.empty()) {
			    std::unordered_set<std::string> existingIds;
			    existingIds.reserve(messages.size());
			    for (const auto &m : messages) {
				    existingIds.insert(m.id);
			    }
			    bool added = false;
			    for (auto it = fetched.rbegin(); it != fetched.rend(); ++it) {
				    if (existingIds.insert(it->id).second) {
					    messages.push_back(*it);
					    added = true;
				    }
			    }
			    if (added) {
				    rebuildLayoutCache();
			    }
		    }
		    if (fetched.size() < 25) {
			    viewingHistory = false;
			    showNewMessageIndicator = false;
			    newMessageCount = 0;
		    }
		    isFetchingNewer = false;
		    Utils::requestRedraw();
	    });
}

void MessageScreen::jumpToMessage(const std::string &targetMsgId) {
	if (targetMsgId.empty() || isJumping) {
		return;
	}
	for (size_t i = 0; i < messages.size(); i++) {
		if (messages[i].id == targetMsgId) {
			selectedIndex = (int)i;
			centerSelectionInView(false);
			highlightedMessageId = targetMsgId;
			highlightTimer = 90;
			Utils::requestRedraw();
			return;
		}
	}

	isJumping = true;
	Discord::DiscordClient::getInstance().fetchMessagesAsync(
	    channelId, 50,
	    [this, token = aliveToken, targetMsgId](const std::vector<Discord::Message> &fetched) {
		    std::lock_guard<std::recursive_mutex> lock(messageMutex);
		    if (!*token) {
			    return;
		    }
		    isJumping = false;
		    bool found = false;
		    for (const auto &m : fetched) {
			    if (m.id == targetMsgId) {
				    found = true;
				    break;
			    }
		    }
		    if (!found) {
			    interactionToast = "message.jump_not_found";
			    Utils::requestRedraw();
			    return;
		    }

		    std::string latestReal = getLatestRealMessageId();
		    viewingHistory =
		        !latestReal.empty() && !fetched.empty() && MessageUtils::isNewerSnowflake(latestReal, fetched.front().id);
		    replaceHistory(fetched);
		    hasMoreHistory = true;
		    isFetchingHistory = false;
		    isFetchingNewer = false;
		    for (size_t i = 0; i < messages.size(); i++) {
			    if (messages[i].id == targetMsgId) {
				    selectedIndex = (int)i;
				    break;
			    }
		    }
		    rebuildLayoutCache();
		    centerSelectionInView(true);
		    highlightedMessageId = targetMsgId;
		    highlightTimer = 90;
		    Utils::requestRedraw();
	    },
	    targetMsgId);
}

void MessageScreen::jumpToLatest() {
	if (isJumping) {
		return;
	}
	isJumping = true;
	Discord::DiscordClient::getInstance().fetchMessagesAsync(
	    channelId, 50, [this, token = aliveToken](const std::vector<Discord::Message> &fetched) {
		    std::lock_guard<std::recursive_mutex> lock(messageMutex);
		    if (!*token) {
			    return;
		    }
		    isJumping = false;
		    viewingHistory = false;
		    hasMoreHistory = true;
		    isFetchingHistory = false;
		    isFetchingNewer = false;
		    showNewMessageIndicator = false;
		    newMessageCount = 0;
		    if (!fetched.empty()) {
			    replaceHistory(fetched);
			    rebuildLayoutCache();
			    scrollToBottom();
		    }
		    Utils::requestRedraw();
	    });
}

bool MessageScreen::sendMessageText(const std::string &rawText) {
	std::string text = rawText;
	size_t first = text.find_first_not_of(" \n\r\t");
	if (first == std::string::npos) {
		return false;
	}
	text = text.substr(first, text.find_last_not_of(" \n\r\t") - first + 1);

	auto &client = Discord::DiscordClient::getInstance();
	if (!client.canSendMessage(channelId)) {
		ScreenManager::getInstance().showToast(TR("message.no_permission"));
		return false;
	}

	channelDrafts.erase(channelId);
	composerExpanded = false;
	if (isReplying()) {
		std::string targetMsgId = replyingToMessageId;
		std::string targetAuthor = replyingToAuthorName;
		clearReply();
		if (viewingHistory) {
			client.sendReply(channelId, text, targetMsgId,
			                 [this, token = aliveToken](const Discord::Message &, bool, int) {
				                 if (!*token) {
					                 return;
				                 }
				                 jumpToLatest();
			                 });
			jumpToLatest();
			return true;
		}
		Discord::Message replyMsg = createOptimisticMessage(text, 19, targetAuthor, targetMsgId);
		{
			std::lock_guard<std::recursive_mutex> lock(messageMutex);
			this->messages.push_back(replyMsg);
			rebuildLayoutCache();
			scrollToBottom();
		}

		client.sendReply(
		    channelId, text, targetMsgId,
		    [this, token = aliveToken, replyMsgId = replyMsg.id](const Discord::Message &sentMsg, bool success,
		                                                         int errorCode) {
			    if (!*token) {
				    return;
			    }
			    this->handleMessageSendResult(replyMsgId, sentMsg, success, errorCode);
		    },
		    replyMsg.nonce);
		return true;
	}

	if (viewingHistory) {
		client.sendMessage(channelId, text, [this, token = aliveToken](const Discord::Message &, bool, int) {
			if (!*token) {
				return;
			}
			jumpToLatest();
		});
		jumpToLatest();
		return true;
	}

	Discord::Message optimisticMsg = createOptimisticMessage(text);
	{
		std::lock_guard<std::recursive_mutex> lock(messageMutex);
		this->messages.push_back(optimisticMsg);
		rebuildLayoutCache();
		scrollToBottom();
	}

	client.sendMessage(
	    channelId, text,
	    [this, token = aliveToken, pendingId = optimisticMsg.id](const Discord::Message &sentMsg, bool success,
	                                                             int errorCode) {
		    if (!*token) {
			    return;
		    }
		    this->handleMessageSendResult(pendingId, sentMsg, success, errorCode);
	    },
	    optimisticMsg.nonce);
	return true;
}

void MessageScreen::openEmojiPicker(EmojiPicker::Mode mode) {
	composerExpanded = false;
	emojiPicker->setMode(mode);
	bottomMode = BottomScreenMode::EMOJI_PICKER;
}

void MessageScreen::popLastDraftUnit() {
	auto it = channelDrafts.find(channelId);
	if (it == channelDrafts.end() || it->second.empty()) {
		return;
	}
	std::string &draft = it->second;
	size_t lastStart = 0;
	size_t cursor = 0;
	while (cursor < draft.size()) {
		lastStart = cursor;
		if (Utils::Utf8::isEmojiStart(draft, cursor)) {
			Utils::Utf8::getEmojiSequence(draft, cursor);
		} else {
			Utils::Utf8::decodeNext(draft, cursor);
		}
	}
	draft.erase(lastStart);
	if (draft.empty()) {
		channelDrafts.erase(it);
		composerExpanded = false;
	}
}

void MessageScreen::openKeyboard() {
	auto &client = Discord::DiscordClient::getInstance();
	if (!client.canSendMessage(channelId)) {
		ScreenManager::getInstance().showToast(TR("message.no_permission"));
		return;
	}

	client.triggerTypingIndicator(channelId);

	auto it = channelDrafts.find(channelId);
	std::string initial = (it != channelDrafts.end()) ? it->second : std::string();
	std::string hint = isReplying() ? TR("common.reply_hint") : TR("common.message_hint");
	auto res = runKeyboard(hint, initial, true, -1, TR("common.confirm"), false);

	if (res.button == SWKBD_BUTTON_RIGHT) {
		if (!res.text.empty()) {
			channelDrafts[channelId] = res.text;
		} else {
			channelDrafts.erase(channelId);
			composerExpanded = false;
		}
	}
}

MessageScreen::KeyboardResult MessageScreen::runKeyboard(const std::string &hint, const std::string &initialText,
                                                         bool multiline, int maxLength, const std::string &confirmLabel,
                                                         bool trim) {
	SwkbdState swkbd;
	char mybuf[4096];
	mybuf[0] = '\0';
	swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, maxLength);
	u32 features =
	    SWKBD_PREDICTIVE_INPUT | SWKBD_DARKEN_TOP_SCREEN | SWKBD_ALLOW_HOME | SWKBD_ALLOW_RESET | SWKBD_ALLOW_POWER;
	if (multiline) {
		features |= SWKBD_MULTILINE;
	}
	swkbdSetFeatures(&swkbd, features);

	// 3DS swkbd handles BMP UTF-16 only; map each emoji sequence to one BMP PUA slot so it shows as one [?].
	// Keep encodedInitial alive through swkbdInputText because swkbdSetInitialText stores only the raw pointer.
	std::vector<std::string> emojiSlots;
	std::string encodedInitial;
	if (!initialText.empty()) {
		encodedInitial = encodeEmojisForSwkbd(initialText, emojiSlots);
		swkbdSetInitialText(&swkbd, encodedInitial.c_str());
	}
	if (!trim) {
		swkbdSetValidation(&swkbd, SWKBD_ANYTHING, 0, 0);
	}
	swkbdSetHintText(&swkbd, hint.c_str());
	swkbdSetButton(&swkbd, SWKBD_BUTTON_LEFT, TR("common.cancel").c_str(), true);
	const std::string rightLabel = confirmLabel.empty() ? TR("common.send") : confirmLabel;
	swkbdSetButton(&swkbd, SWKBD_BUTTON_RIGHT, rightLabel.c_str(), true);

	SwkbdButton button = swkbdInputText(&swkbd, mybuf, sizeof(mybuf));
	std::string content = decodeEmojisFromSwkbd(mybuf, emojiSlots);

	if (trim && !content.empty()) {
		size_t first = content.find_first_not_of(" \n\r\t");
		if (first != std::string::npos) {
			content = content.substr(first, content.find_last_not_of(" \n\r\t") - first + 1);
		} else {
			content = "";
		}
	}

	return {(int)button, content};
}

void MessageScreen::showMessageOptions() {
	if (isForumView) {
		return;
	}

	if (this->messages.empty() || selectedIndex < 0 || selectedIndex >= (int)this->messages.size()) {
		return;
	}

	const Discord::Message &msg = this->messages[selectedIndex];
	if (!msg.showsContent() && msg.type != 7) {
		return;
	}

	ensureSelectionVisible();

	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	bool isMine = (msg.author.id == client.getCurrentUser().id);

	menuOptions.clear();
	menuActions.clear();

	auto addOption = [&](const std::string &actionId, const std::string &i18nKey) {
		menuActions.push_back(actionId);
		menuOptions.push_back(Core::I18n::getInstance().get(i18nKey));
	};

	bool canSend = client.canSendMessage(channelId);

	std::string formattedContent = msg.displayContent;
	bool hasSpoiler =
	    !formattedContent.empty() && UI::MarkdownRenderer::get(formattedContent, 350.0f, 0.4f)->hasSpoiler;
	hasSpoiler = hasSpoiler || blocksHaveSpoiler(msg.blocks);
	for (const auto &attach : msg.attachments) {
		hasSpoiler = hasSpoiler || attach.spoiler;
	}

	if (!msg.isEphemeral()) {
		// Place Reply first because pressing A on a message already opens reactions.
		if (canSend) {
			addOption("Reply", "message.menu.reply");
		}
		if (!msg.referencedMessageId.empty()) {
			addOption("JumpToReply", "message.menu.jump_to_reply");
		}
		addOption("React", "message.menu.react");
		if (isMine && canSend) {
			addOption("Edit", "message.menu.edit");
		}
	}

	if (hasSpoiler) {
		addOption("ToggleSpoiler",
		          revealedSpoilers.count(msg.id) ? "message.menu.hide_spoiler" : "message.menu.reveal_spoiler");
	}

	bool hasFailed = false;
	for (const auto &attach : msg.attachments) {
		std::string url = attach.proxy_url.empty() ? attach.url : attach.proxy_url;
		if (ImageManager::getInstance().getImageInfo(url).failed ||
		    ImageManager::getInstance().getImageInfo(attach.url).failed) {
			hasFailed = true;
			break;
		}
	}
	if (!hasFailed) {
		for (const auto &sticker : msg.stickers) {
			if (ImageManager::getInstance().getImageInfo(stickerUrl(sticker)).failed) {
				hasFailed = true;
				break;
			}
		}
	}
	if (!hasFailed) {
		for (const auto &embed : msg.embeds) {
			if (!embed.image_url.empty() && (ImageManager::getInstance().getImageInfo(embed.image_url).failed ||
			                                 ImageManager::getInstance().getImageInfo(embed.image_proxy_url).failed)) {
				hasFailed = true;
				break;
			}
			if (!embed.thumbnail_url.empty() &&
			    (ImageManager::getInstance().getImageInfo(embed.thumbnail_url).failed ||
			     ImageManager::getInstance().getImageInfo(embed.thumbnail_proxy_url).failed)) {
				hasFailed = true;
				break;
			}
		}
	}

	if (hasFailed) {
		addOption("Retry", "message.menu.retry");
	}

	if (msg.isEphemeral()) {
		addOption("Dismiss", "message.menu.dismiss");
	} else if (isMine || client.canManageMessages(channelId)) {
		addOption("Delete", "message.menu.delete");
	}

	addOption("Cancel", "message.menu.cancel");

	menuDeleteConfirm = false;
	menuRepeatTimer = 0;
	isMenuOpen = true;
	menuIndex = 0;
}

std::string MessageScreen::getLatestRealMessageId() const {
	for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
		if (it->id.substr(0, 8) != "pending_" && !it->isEphemeral()) {
			return it->id;
		}
	}
	return "";
}

void MessageScreen::replaceHistory(const std::vector<Discord::Message> &newestFirst) {
	std::vector<Discord::Message> ephemeral;
	std::copy_if(messages.begin(), messages.end(), std::back_inserter(ephemeral),
	             [](const Discord::Message &msg) { return msg.isEphemeral(); });

	messages.assign(newestFirst.rbegin(), newestFirst.rend());
	for (auto &msg : ephemeral) {
		auto next = std::find_if(messages.begin(), messages.end(), [&msg](const Discord::Message &other) {
			return MessageUtils::isNewerSnowflake(other.id, msg.id);
		});
		messages.insert(next, std::move(msg));
	}
}

void MessageScreen::removeSelectedMessage() {
	messages.erase(messages.begin() + selectedIndex);
	if (selectedIndex >= (int)messages.size()) {
		selectedIndex = std::max(0, (int)messages.size() - 1);
	}
	rebuildLayoutCache();
}

bool MessageScreen::selectedIsEphemeral() const {
	return selectedIndex >= 0 && selectedIndex < (int)messages.size() && messages[selectedIndex].isEphemeral();
}

void MessageScreen::checkAndMarkChannelRead() {
	std::string latestRealId = getLatestRealMessageId();
	if (latestRealId.empty() || latestRealId == lastMarkedMessageId) {
		return;
	}
	lastMarkedMessageId = latestRealId;
	Discord::DiscordClient::getInstance().markChannelReadLatest(channelId, latestRealId);
}

Discord::Message MessageScreen::createOptimisticMessage(const std::string &content, int type,
                                                        const std::string &referencedAuthor,
                                                        const std::string &referencedId) {
	Discord::Message msg;
	msg.id = "pending_" + std::to_string(osGetTime());
	msg.nonce = msg.id;
	msg.content = content;
	msg.displayContent = UI::MessageUtils::buildDisplayContent(msg);
	msg.channelId = channelId;
	msg.author = Discord::DiscordClient::getInstance().getCurrentUser();
	msg.timestamp = TR("message.status.sending");
	msg.type = type;
	msg.referencedAuthorName = referencedAuthor;
	msg.referencedMessageId = referencedId;
	return msg;
}

void MessageScreen::handleMessageSendResult(const std::string &pendingId, const Discord::Message &sentMsg, bool success,
                                            int errorCode) {
	std::lock_guard<std::recursive_mutex> lock(messageMutex);
	if (!*aliveToken) {
		return;
	}
	for (auto &msg : this->messages) {
		if (msg.id == pendingId || (!pendingId.empty() && msg.nonce == pendingId)) {
			if (success) {
				if (msg.id.substr(0, 8) == "pending_") {
					msg = sentMsg;
					Logger::log("Updated pending message with confirmed ID: %s", sentMsg.id.c_str());
				} else {
					Logger::log("Pending message already confirmed via Gateway: %s", msg.id.c_str());
				}
			} else {
				msg.timestamp = TR("message.status.failed");
				Logger::log("Message send failed with code: %d", errorCode);
			}
			break;
		}
	}
	rebuildLayoutCache();
	scrollToBottom();
}

void MessageScreen::onMessageCreate(const Discord::Message &msg) {
	if (msg.channelId != channelId) {
		return;
	}
	std::lock_guard<std::recursive_mutex> lock(messageMutex);
	bool found = false;
	for (auto &m : this->messages) {
		if (m.id == msg.id) {
			m = msg;
			found = true;
			break;
		}
		if (m.id.substr(0, 8) == "pending_" && !msg.nonce.empty() && m.nonce == msg.nonce) {
			m = msg;
			found = true;
			break;
		}
	}
	if (!found) {
		if (viewingHistory && !msg.isEphemeral()) {
			showNewMessageIndicator = true;
			newMessageCount++;
			return;
		}
		this->messages.push_back(msg);
		bool following = followsNewMessages();
		rebuildLayoutCache();
		syncScrollAfterRebuild(following, true);
		if (!following) {
			showNewMessageIndicator = true;
			newMessageCount++;
		}
	} else {
		rebuildLayoutCache();
	}
}

void MessageScreen::onMessageUpdate(const Discord::Message &msg) {
	if (msg.channelId != channelId) {
		return;
	}
	std::lock_guard<std::recursive_mutex> lock(messageMutex);
	for (auto &m : this->messages) {
		if (m.id == msg.id) {
			bool atBottom = isAtBottom();
			m = msg;
			rebuildLayoutCache();
			syncScrollAfterRebuild(atBottom);
			break;
		}
	}
}

void MessageScreen::onMessageDelete(const std::string &msgId) {
	std::lock_guard<std::recursive_mutex> lock(messageMutex);
	if (msgId == replyingToMessageId) {
		clearReply();
	}
	for (auto it = this->messages.begin(); it != this->messages.end(); ++it) {
		if (it->id == msgId) {
			this->messages.erase(it);
			rebuildLayoutCache();
			break;
		}
	}
}

void MessageScreen::onReaction(const std::string &messageId, const Discord::Emoji &emoji, const std::string &userId,
                               bool added) {
	std::lock_guard<std::recursive_mutex> lock(messageMutex);
	auto msg =
	    std::find_if(messages.begin(), messages.end(), [&](const Discord::Message &m) { return m.id == messageId; });
	if (msg == messages.end()) {
		return;
	}

	bool isMe = userId == Discord::DiscordClient::getInstance().getCurrentUser().id;
	auto &reactions = msg->reactions;
	auto it = std::find_if(reactions.begin(), reactions.end(),
	                       [&](const Discord::Reaction &r) { return r.emoji.matches(emoji); });
	// Our own reactions arrive twice, once when requested and once from the gateway.
	if (added) {
		if (it != reactions.end() && isMe && it->me) {
			return;
		}
		if (it == reactions.end()) {
			it = reactions.insert(reactions.end(), Discord::Reaction{emoji, 0, false});
		}
		it->count++;
		it->me = it->me || isMe;
	} else {
		if (it == reactions.end() || (isMe && !it->me)) {
			return;
		}
		it->count--;
		it->me = it->me && !isMe;
		if (it->count <= 0) {
			reactions.erase(it);
		}
	}

	bool atBottom = isAtBottom();
	rebuildLayoutCache();
	syncScrollAfterRebuild(atBottom);
}

bool MessageScreen::isAtBottom() const {
	float maxScroll = std::max(0.0f, totalContentHeight - 240.0f);
	return targetScrollY >= maxScroll - 5.0f;
}

bool MessageScreen::followsNewMessages() const { return isAtBottom() && !componentMode; }

void MessageScreen::syncScrollAfterRebuild(bool wasAtBottom, bool updateSelection) {
	if (!wasAtBottom || componentMode) {
		return;
	}
	if (bottomMode != BottomScreenMode::EMOJI_PICKER) {
		if (updateSelection && !messages.empty()) {
			selectedIndex = (int)messages.size() - 1;
		}
		scrollToBottom();
	} else {
		float maxScroll = std::max(0.0f, totalContentHeight - 240.0f);
		targetScrollY = maxScroll;
		currentScrollY = maxScroll;
	}
}

void MessageScreen::scrollToBottom() {
	if (this->messages.empty()) {
		return;
	}

	selectedIndex = this->messages.size() - 1;

	const float SCREEN_HEIGHT = 240.0f;
	float maxScroll = std::max(0.0f, totalContentHeight - SCREEN_HEIGHT);
	targetScrollY = maxScroll;
	currentScrollY = maxScroll;

	showNewMessageIndicator = false;
	newMessageCount = 0;
}

size_t MessageScreen::messageFingerprint(const Discord::Message &msg) {
	size_t fp = std::hash<std::string>{}(msg.displayContent);
	auto mix = [&fp](size_t v) { fp = fp * 31 + v; };

	mix(std::hash<std::string>{}(msg.timestamp));
	mix(msg.edited_timestamp.size());
	mix(msg.type);
	mix(msg.flags);

	mix(msg.reactions.size());
	for (const auto &react : msg.reactions) {
		mix((size_t)react.count * 2 + (react.me ? 1 : 0));
	}

	mix(msg.embeds.size());
	for (const auto &embed : msg.embeds) {
		mix(embed.title.size() * 7 + embed.description.size() * 13 + embed.fields.size() * 17);
		mix(embed.image_url.size() + embed.thumbnail_url.size() + (size_t)embed.image_width +
		    (size_t)embed.thumbnail_width);
	}

	mix(msg.attachments.size());
	for (const auto &attach : msg.attachments) {
		mix(attach.filename.size() + (size_t)attach.width * 3 + (size_t)attach.height * 5);
	}

	mix(msg.stickers.size());
	mix(msg.interactionName.size());
	mix(blocksFingerprint(msg.blocks));

	if (msg.hasPoll) {
		mix(msg.poll.answers.size());
		for (const auto &answer : msg.poll.answers) {
			mix((size_t)answer.count * 2 + (answer.meVoted ? 1 : 0));
		}
	}

	return fp;
}

void MessageScreen::buildMessageCache(const Discord::Message &msg, MessageRenderCache &cache) {
	cache.dateKey = MessageUtils::getLocalDateString(msg.timestamp);
	cache.headerTimestamp = MessageUtils::formatTimestamp(msg.timestamp);

	if (msg.hasPoll) {
		float pollMaxWidth = 400.0f - 42.0f - 10.0f;
		cache.pollHeight = calculatePollHeight(msg.poll, pollMaxWidth);
		cache.pollQuestionLines = MessageUtils::wrapText(msg.poll.question, pollMaxWidth - POLL_PAD * 2.0f, 0.45f);
	}

	cache.isEmojiOnly = MessageUtils::isEmojiOnly(msg.displayContent, cache.emojiCount);
	if (!cache.isEmojiOnly || cache.emojiCount > 10) {
		cache.contentLayout = UI::MarkdownRenderer::get(msg.displayContent, 350.0f, 0.4f);
	}

	if (!msg.blocks.empty()) {
		BlockPass pass{msg};
		pass.layouts = &cache.blockLayouts;
		layoutBlocks(msg.blocks, 0.0f, 0.0f, BLOCK_WIDTH, pass);
	}

	for (const auto &attach : msg.attachments) {
		if (isImageAttachment(attach)) {
			cache.dependsOnImages = true;
			break;
		}
	}

	for (const auto &embed : msg.embeds) {
		EmbedRenderCache eCache;
		float maxW = 400.0f - 42.0f - 10.0f;
		eCache.layout = getEmbedLayout(embed, maxW);
		eCache.height = calculateEmbedHeight(embed, maxW);

		if (eCache.layout.hasMedia) {
			cache.dependsOnImages = true;
		}

		if (!embed.provider_name.empty()) {
			eCache.providerLayout = UI::MarkdownRenderer::get(embed.provider_name, eCache.layout.pixelWidth, 0.32f,
			                                                  11.0f / 0.32f, 0, false);
		}
		if (!embed.author_name.empty()) {
			eCache.authorLayout =
			    UI::MarkdownRenderer::get(embed.author_name, eCache.layout.pixelWidth, 0.38f, 11.0f / 0.38f, 0, false);
		}
		using UI::MarkdownRenderer::EMBED_STYLES;
		if (!embed.title.empty()) {
			eCache.titleLayout = UI::MarkdownRenderer::get(embed.title, eCache.layout.pixelWidth, 0.42f, 14.0f / 0.42f,
			                                               EMBED_STYLES, false);
		}
		if (!embed.description.empty()) {
			eCache.descriptionLayout = UI::MarkdownRenderer::get(embed.description, eCache.layout.pixelWidth, 0.36f,
			                                                     11.0f / 0.36f, EMBED_STYLES, false);
		}
		for (const auto &field : embed.fields) {
			auto nLayout = UI::MarkdownRenderer::get(field.name, eCache.layout.pixelWidth, 0.35f, 11.0f / 0.35f,
			                                         EMBED_STYLES, false);
			auto vLayout = UI::MarkdownRenderer::get(field.value, eCache.layout.pixelWidth, 0.34f, 11.0f / 0.34f,
			                                         EMBED_STYLES, false);
			eCache.fieldLayouts.push_back({nLayout, vLayout});
		}
		if (!embed.footer_text.empty()) {
			eCache.footerLayout =
			    UI::MarkdownRenderer::get(embed.footer_text, eCache.layout.pixelWidth, 0.30f, 10.0f / 0.30f, 0, false);
		}
		cache.embeds.push_back(eCache);
	}
}

void MessageScreen::rebuildLayoutCache() {
	std::vector<MessageRenderCache> oldCaches;
	oldCaches.swap(renderCaches);

	messagePositions.clear();
	messageHeights.clear();
	embedHeightCache.clear();

	if (messages.empty()) {
		totalContentHeight = 0.0f;
		return;
	}

	std::unordered_map<std::string, size_t> oldIndex;
	oldIndex.reserve(oldCaches.size());
	for (size_t i = 0; i < oldCaches.size(); i++) {
		oldIndex.emplace(oldCaches[i].msgId, i);
	}

	uint32_t generation = ImageManager::getInstance().getGeneration();
	static const std::string noPrev;

	float y = 10.0f;
	std::string lastDate = "";

	for (size_t i = 0; i < this->messages.size(); i++) {
		const Discord::Message &msg = this->messages[i];
		const std::string &prevId = (i > 0) ? this->messages[i - 1].id : noPrev;
		size_t fingerprint = messageFingerprint(msg);

		MessageRenderCache cache;
		bool reused = false;

		auto oldIt = oldIndex.find(msg.id);
		if (oldIt != oldIndex.end()) {
			MessageRenderCache &old = oldCaches[oldIt->second];
			if (old.fingerprint == fingerprint && old.prevId == prevId &&
			    (!old.dependsOnImages || old.imageGeneration == generation)) {
				cache = std::move(old);
				reused = true;
			}
		}

		if (!reused) {
			buildMessageCache(msg, cache);
			cache.msgId = msg.id;
			cache.prevId = prevId;
			cache.fingerprint = fingerprint;
			cache.imageGeneration = generation;
			cache.canGroupWithPrev = (i > 0) && MessageUtils::canGroupWithPrevious(msg, this->messages[i - 1]);
		}

		bool showHeader = !cache.canGroupWithPrev;

		if (msg.id.substr(0, 8) != "pending_") {
			if (msg.timestamp != TR("message.status.sending") && msg.timestamp != TR("message.status.failed")) {
				if (cache.dateKey != lastDate) {
					y += 28.0f;
					lastDate = cache.dateKey;
					showHeader = true;
				}
			}
		}

		cache.showDateSeparator = false;
		cache.dateString.clear();
		if (i == 0) {
			cache.showDateSeparator = true;
			cache.dateString = cache.dateKey;
		} else if (msg.timestamp != TR("message.status.sending")) {
			cache.dateString = cache.dateKey;
			if (cache.dateString != renderCaches[i - 1].dateKey) {
				cache.showDateSeparator = true;
			}
		}

		float h = cache.height;
		if (!reused || cache.showHeader != showHeader || h <= 0.0f) {
			h = calculateMessageHeight(msg, showHeader);
		}
		cache.showHeader = showHeader;

		messagePositions.push_back(y);
		messageHeights.push_back(h);
		cache.position = y;
		cache.height = h;
		renderCaches.push_back(std::move(cache));

		y += h;
	}

	cacheDayStamp = (MessageUtils::getUtcNow() + (time_t)MessageUtils::get3DSLocalTimeOffset()) / 86400;

	totalContentHeight = y + 2.0f;

	const float SCREEN_HEIGHT = 240.0f;
	float maxScroll = std::max(0.0f, totalContentHeight - SCREEN_HEIGHT);

	if (targetScrollY > maxScroll) {
		targetScrollY = maxScroll;
	}
	if (currentScrollY > maxScroll) {
		currentScrollY = maxScroll;
	}
}

void MessageScreen::centerSelectionInView(bool snap) {
	if (selectedIndex < 0 || selectedIndex >= (int)this->messages.size() || messagePositions.empty()) {
		return;
	}
	const float SCREEN_HEIGHT = 240.0f;
	float msgY = messagePositions[selectedIndex];
	float msgH = messageHeights[selectedIndex];
	float maxScroll = std::max(0.0f, totalContentHeight - SCREEN_HEIGHT);
	targetScrollY = std::clamp(msgY + msgH / 2.0f - SCREEN_HEIGHT / 2.0f, 0.0f, maxScroll);
	if (snap) {
		currentScrollY = targetScrollY;
	}
}

void MessageScreen::ensureSelectionVisible() {
	if (selectedIndex < 0 || selectedIndex >= (int)this->messages.size()) {
		return;
	}

	if (messagePositions.empty()) {
		return;
	}

	const float SCREEN_HEIGHT = 240.0f;
	const float TOP_MARGIN = 20.0f;
	const float BOTTOM_MARGIN = 20.0f;

	float msgY = messagePositions[selectedIndex];
	float msgH = messageHeights[selectedIndex];

	float visibleTop = targetScrollY;
	float visibleBottom = targetScrollY + SCREEN_HEIGHT;

	if (msgY < visibleTop + TOP_MARGIN) {
		targetScrollY = msgY - TOP_MARGIN;
	} else if (msgY + msgH > visibleBottom - BOTTOM_MARGIN) {
		targetScrollY = (msgY + msgH) - SCREEN_HEIGHT + BOTTOM_MARGIN;
	}

	float maxScroll = std::max(0.0f, totalContentHeight - SCREEN_HEIGHT);
	targetScrollY = std::clamp(targetScrollY, 0.0f, maxScroll);
}

void MessageScreen::renderMenu() {
	if (!isMenuOpen || menuOptions.empty()) {
		return;
	}

	drawOverlay(0.98f);

	constexpr float ITEM_H = 26.0f;
	constexpr float PAD_V = 6.0f;
	constexpr float PAD_L = 12.0f;
	constexpr float PAD_R = 14.0f;
	constexpr float SEP_H = 1.0f;
	constexpr float RADIUS = 10.0f;

	u32 bg = ScreenManager::colorBackground();
	u32 bgd = ScreenManager::colorBackgroundDark();
	u32 sep = (ScreenManager::colorSeparator() & 0x00FFFFFFu) | (55u << 24);
	u32 selCol = ScreenManager::colorSelection();
	u32 errCol = ScreenManager::colorError();
	u32 txtCol = ScreenManager::colorText();
	u32 dimCol = ScreenManager::colorTextMuted();
	u32 whiteCol = ScreenManager::colorWhite();

	const std::string deleteConfirmLabel = TR("message.menu.delete_confirm");
	float menuW = 190.0f;
	for (size_t i = 0; i < menuOptions.size(); i++) {
		const std::string &label =
		    (menuActions[i] == "Delete" && menuDeleteConfirm) ? deleteConfirmLabel : menuOptions[i];
		float need = PAD_L + measureRichText(label, 0.48f, 0.48f) + PAD_R;
		if (need > menuW) {
			menuW = need;
		}
	}
	menuW = std::min(menuW, 260.0f);

	auto needsSepBefore = [&](size_t i) {
		if (i == 0) {
			return false;
		}
		const std::string &a = menuActions[i];
		return a == "Delete" || a == "Dismiss" || a == "Cancel";
	};

	float menuH = PAD_V * 2.0f;
	for (size_t i = 0; i < menuOptions.size(); i++) {
		if (needsSepBefore(i)) {
			menuH += SEP_H;
		}
		menuH += ITEM_H;
	}

	float menuX = (400.0f - menuW) / 2.0f;
	float menuY = (240.0f - menuH) / 2.0f;

	drawRoundedRect(menuX - 1.0f, menuY - 1.0f, 0.989f, menuW + 2.0f, menuH + 2.0f, RADIUS + 1.0f, bgd);
	drawRoundedRect(menuX, menuY, 0.99f, menuW, menuH, RADIUS, bg);

	float curY = menuY + PAD_V;

	for (size_t i = 0; i < menuOptions.size(); i++) {
		if (needsSepBefore(i)) {
			C2D_DrawRectSolid(menuX + 10.0f, curY, 0.992f, menuW - 20.0f, SEP_H, sep);
			curY += SEP_H;
		}

		const std::string &action = menuActions[i];
		bool isDestructive = (action == "Delete" || action == "Dismiss");
		bool isCancel = (action == "Cancel");
		bool isSelected = (i == (size_t)menuIndex);

		if (isSelected) {
			drawRoundedRect(menuX + 5.0f, curY + 1.0f, 0.993f, menuW - 10.0f, ITEM_H - 2.0f, 6.0f,
			                isDestructive ? errCol : selCol);
		}

		const std::string &rawLabel =
		    (action == "Delete" && menuDeleteConfirm) ? deleteConfirmLabel : menuOptions[i];
		std::string label = getTruncatedRichText(rawLabel, menuW - PAD_L - PAD_R, 0.48f, 0.48f);
		u32 textCol = isSelected ? whiteCol : (isDestructive ? errCol : (isCancel ? dimCol : txtCol));
		drawRichText(menuX + PAD_L, curY + (ITEM_H - 13.0f) / 2.0f, 0.995f, 0.48f, 0.48f, textCol, label);

		curY += ITEM_H;
	}
}

float MessageScreen::calculateEmbedHeight(const Discord::Embed &embed, float maxWidth) {
	std::string keyStr = embed.title + "|" + embed.description + "|" + embed.author_name + "|" + embed.image_url + "|" +
	                     embed.thumbnail_url + "|" + embed.gif_url + "|" + embed.footer_text + "|" +
	                     std::to_string((int)maxWidth);
	for (const auto &f : embed.fields) {
		keyStr += "|" + f.name + "|" + f.value;
	}
	size_t hashKey = std::hash<std::string>{}(keyStr);
	auto it = embedHeightCache.find(hashKey);
	if (it != embedHeightCache.end()) {
		return it->second;
	}

	EmbedLayout layout = getEmbedLayout(embed, maxWidth);

	ImageManager::ImageInfo mediaInfo;
	if (layout.hasMedia) {
		mediaInfo = ImageManager::getInstance().getImageInfo(embedMediaUrl(embed, layout));
	}

	float h = layout.isSimpleMedia ? 0.0f : 10.0f;

	if (!embed.provider_name.empty()) {
		h += 11.0f;
	}
	if (!embed.author_name.empty()) {
		h += UI::MarkdownRenderer::get(embed.author_name, layout.pixelWidth, 0.38f, 11.0f / 0.38f, 0, false)->height;
	}
	using UI::MarkdownRenderer::EMBED_STYLES;
	if (!embed.title.empty()) {
		h += UI::MarkdownRenderer::get(embed.title, layout.pixelWidth, 0.42f, 14.0f / 0.42f, EMBED_STYLES, false)
		         ->height;
	}
	if (!embed.description.empty()) {
		h += UI::MarkdownRenderer::get(embed.description, layout.pixelWidth, 0.36f, 11.0f / 0.36f, EMBED_STYLES, false)
		         ->height;
	}
	h += 4.0f;

	for (const auto &field : embed.fields) {
		h +=
		    UI::MarkdownRenderer::get(field.name, layout.pixelWidth, 0.35f, 11.0f / 0.35f, EMBED_STYLES, false)->height;
		h += UI::MarkdownRenderer::get(field.value, layout.pixelWidth, 0.34f, 11.0f / 0.34f, EMBED_STYLES, false)
		         ->height;
		h += 2.0f;
	}

	if (!embed.footer_text.empty()) {
		h += UI::MarkdownRenderer::get(embed.footer_text, layout.pixelWidth, 0.30f, 10.0f / 0.30f, 0, false)->height;
	}

	if (layout.showThumbnailOnRight) {
		h = std::max(h, 72.0f);
	}

	if (layout.hasImage || (layout.isMedia && layout.hasMedia)) {
		int imgW = layout.hasImage ? embed.image_width : embed.thumbnail_width;
		int imgH = layout.hasImage ? embed.image_height : embed.thumbnail_height;
		if (mediaInfo.tex) {
			imgW = mediaInfo.originalW;
			imgH = mediaInfo.originalH;
		}

		float availableMaxWidth = maxWidth - (layout.isSimpleMedia ? 0.0f : 16.0f);
		availableMaxWidth = std::min(availableMaxWidth, 330.0f);
		float drawW = availableMaxWidth;

		float imgHeight = 100.0f;
		if (imgW > 0 && imgH > 0) {
			if (imgW < 160) {
				drawW = (float)imgW;
			}

			float aspect = (float)imgW / imgH;
			imgHeight = drawW / aspect;
			if (imgHeight > 220.0f) {
				imgHeight = 220.0f;
				drawW = imgHeight * aspect;
			}
		} else {
			imgHeight = drawW * 0.75f;
		}
		h += imgHeight + 4.0f;
	}

	embedHeightCache[hashKey] = h;
	return h;
}

float MessageScreen::renderEmbed(const Discord::Embed &embed, float x, float y, float maxWidth,
                                 const EmbedRenderCache *embedCache) {
	EmbedLayout layout = embedCache ? embedCache->layout : getEmbedLayout(embed, maxWidth);

	u32 embedColor = embed.color != 0
	                     ? C2D_Color32((embed.color >> 16) & 0xFF, (embed.color >> 8) & 0xFF, embed.color & 0xFF, 255)
	                     : C2D_Color32(32, 102, 148, 255);
	float embedH = embedCache ? embedCache->height : calculateEmbedHeight(embed, maxWidth);

	if (!layout.isSimpleMedia) {
		C2D_DrawRectSolid(x, y, 0.4f, maxWidth, embedH, ScreenManager::colorEmbed());
		C2D_DrawRectSolid(x, y, 0.45f, 4.0f, embedH, embedColor);
	}

	float currentY = y + (layout.isSimpleMedia ? 0.0f : 5.0f);
	float textX = x + (layout.isSimpleMedia ? 0.0f : 8.0f);

	if (!embed.provider_name.empty()) {
		drawText(textX, currentY, 0.5f, 0.32f, 0.32f, ScreenManager::colorTextMuted(), embed.provider_name);
		currentY += 11.0f;
	}
	if (!embed.author_name.empty()) {
		auto l = (embedCache && embedCache->authorLayout)
		             ? embedCache->authorLayout
		             : UI::MarkdownRenderer::get(embed.author_name, layout.pixelWidth, 0.38f, 11.0f / 0.38f, 0, false);
		UI::MarkdownRenderer::draw(*l, textX, currentY, 0.5f, ScreenManager::colorText(), (size_t)-1, false, true);
		currentY += l->height;
	}
	using UI::MarkdownRenderer::EMBED_STYLES;
	if (!embed.title.empty()) {
		auto l =
		    (embedCache && embedCache->titleLayout)
		        ? embedCache->titleLayout
		        : UI::MarkdownRenderer::get(embed.title, layout.pixelWidth, 0.42f, 14.0f / 0.42f, EMBED_STYLES, false);
		UI::MarkdownRenderer::draw(*l, textX, currentY, 0.5f, ScreenManager::colorText(), (size_t)-1, false, true);
		currentY += l->height;
	}
	if (!embed.description.empty()) {
		auto l = (embedCache && embedCache->descriptionLayout)
		             ? embedCache->descriptionLayout
		             : UI::MarkdownRenderer::get(embed.description, layout.pixelWidth, 0.36f, 11.0f / 0.36f,
		                                         EMBED_STYLES, false);
		UI::MarkdownRenderer::draw(*l, textX, currentY, 0.5f, ScreenManager::colorText(), (size_t)-1, false, true);
		currentY += l->height;
	}
	for (size_t fi = 0; fi < embed.fields.size(); fi++) {
		const auto &field = embed.fields[fi];
		auto n =
		    (embedCache && fi < embedCache->fieldLayouts.size() && embedCache->fieldLayouts[fi].first)
		        ? embedCache->fieldLayouts[fi].first
		        : UI::MarkdownRenderer::get(field.name, layout.pixelWidth, 0.35f, 11.0f / 0.35f, EMBED_STYLES, false);
		UI::MarkdownRenderer::draw(*n, textX, currentY, 0.5f, ScreenManager::colorText(), (size_t)-1, false, true);
		currentY += n->height;

		auto v =
		    (embedCache && fi < embedCache->fieldLayouts.size() && embedCache->fieldLayouts[fi].second)
		        ? embedCache->fieldLayouts[fi].second
		        : UI::MarkdownRenderer::get(field.value, layout.pixelWidth, 0.34f, 11.0f / 0.34f, EMBED_STYLES, false);
		UI::MarkdownRenderer::draw(*v, textX, currentY, 0.5f, ScreenManager::colorTextMuted(), (size_t)-1, false, true);
		currentY += v->height;
		currentY += 2.0f;
	}
	if (!embed.footer_text.empty()) {
		auto l = (embedCache && embedCache->footerLayout)
		             ? embedCache->footerLayout
		             : UI::MarkdownRenderer::get(embed.footer_text, layout.pixelWidth, 0.30f, 10.0f / 0.30f, 0, false);
		UI::MarkdownRenderer::draw(*l, textX, currentY, 0.5f, ScreenManager::colorTextMuted(), (size_t)-1, false, true);
		currentY += l->height;
	}

	if (layout.showThumbnailOnRight) {
		float minH = 72.0f;
		if (currentY - y < minH) {
			currentY = y + minH;
		}
	} else if (!layout.isSimpleMedia) {
		currentY += 5.0f;
	}

	if (layout.showThumbnailOnRight) {
		std::string thumbUrl = !embed.thumbnail_proxy_url.empty() ? embed.thumbnail_proxy_url : embed.thumbnail_url;
		float thumbMaxSize = 64.0f;
		float thumbX = x + maxWidth - thumbMaxSize - 4.0f;
		float thumbY = y + 5.0f;
		auto thumbInfo = ImageManager::getInstance().getImageInfo(thumbUrl);
		if (thumbInfo.tex) {
			float scaleX = thumbMaxSize / thumbInfo.originalW;
			float scaleY = thumbMaxSize / thumbInfo.originalH;
			float scale = std::min(scaleX, scaleY);
			float uMax = (float)thumbInfo.originalW / thumbInfo.tex->width;
			float vMax = (float)thumbInfo.originalH / thumbInfo.tex->height;
			Tex3DS_SubTexture subtex = {
			    (u16)thumbInfo.originalW, (u16)thumbInfo.originalH, 0.0f, 1.0f, uMax, 1.0f - vMax};
			C2D_Image img = {thumbInfo.tex, &subtex};
			C2D_DrawImageAt(img, thumbX, thumbY, 0.49f, nullptr, scale, scale);
		} else if (thumbInfo.failed) {
			C2D_DrawRectSolid(thumbX, thumbY, 0.49f, thumbMaxSize, thumbMaxSize, C2D_Color32(60, 40, 40, 255));
		} else {
			ImageManager::getInstance().prefetch(thumbUrl, embed.thumbnail_width, embed.thumbnail_height,
			                                     Network::RequestPriority::INTERACTIVE);
			C2D_DrawRectSolid(thumbX, thumbY, 0.49f, thumbMaxSize, thumbMaxSize, ScreenManager::colorEmbedMedia());
			drawText(thumbX + 4.0f, thumbY + (thumbMaxSize / 2) - 5.0f, 0.5f, 0.28f, 0.28f,
			         ScreenManager::colorTextMuted(), TR("common.loading"));
		}
	}

	if (layout.hasImage || (layout.isMedia && layout.hasMedia)) {
		std::string mediaUrl = embedMediaUrl(embed, layout);
		int imgW = layout.hasImage ? embed.image_width : embed.thumbnail_width;
		int imgH = layout.hasImage ? embed.image_height : embed.thumbnail_height;
		auto info = ImageManager::getInstance().getImageInfo(mediaUrl);
		if (info.tex) {
			imgW = info.originalW;
			imgH = info.originalH;
		}

		float availableMaxWidth = maxWidth - (layout.isSimpleMedia ? 0.0f : 16.0f);
		availableMaxWidth = std::min(availableMaxWidth, 330.0f);
		float drawW = availableMaxWidth;

		float drawH = 100.0f;
		if (imgW > 0 && imgH > 0) {
			if (imgW < 160) {
				drawW = (float)imgW;
			}

			float aspect = (float)imgW / imgH;
			drawH = drawW / aspect;
			if (drawH > 220.0f) {
				drawH = 220.0f;
				drawW = drawH * aspect;
			}
		} else {
			drawH = drawW * 0.75f;
		}

		if (info.tex) {
			float uMax = (float)info.originalW / info.tex->width;
			float vMax = (float)info.originalH / info.tex->height;
			Tex3DS_SubTexture subtex = {(u16)info.originalW, (u16)info.originalH, 0.0f, 1.0f, uMax, 1.0f - vMax};
			C2D_Image img = {info.tex, &subtex};
			C2D_DrawImageAt(img, textX, currentY, 0.49f, nullptr, drawW / info.originalW, drawH / info.originalH);
			markDrawnIfVisible(info, currentY, drawH);
		} else if (info.failed) {
			u32 errorBg = C2D_Color32(60, 40, 40, 255);
			C2D_DrawRectSolid(textX, currentY, 0.49f, drawW, drawH, errorBg);
			drawText(textX + 5, currentY + (drawH / 2) - 6, 0.5f, 0.35f, 0.35f, ScreenManager::colorError(),
			         TR("message.image_failed"));
		} else {
			ImageManager::getInstance().prefetch(mediaUrl, imgW, imgH, Network::RequestPriority::INTERACTIVE);
			C2D_DrawRectSolid(textX, currentY, 0.49f, drawW, drawH,
			                  layout.isSimpleMedia ? ScreenManager::colorBackgroundDark()
			                                       : ScreenManager::colorEmbedMedia());
			drawText(textX + 5, currentY + (drawH / 2) - 6, 0.5f, 0.35f, 0.35f, ScreenManager::colorTextMuted(),
			         TR("common.loading"));
		}
		currentY += drawH + 4.0f;
	}

	if (layout.showThumbnailOnRight) {
		float minH = 72.0f;
		if (currentY - y < minH) {
			currentY = y + minH;
		}
	} else if (!layout.isSimpleMedia) {
		currentY += 5.0f;
	}

	return currentY - y;
}
void MessageScreen::renderComposerBar(const BottomLayout &layout, bool canSend, bool emojiOpen) {
	if (!layout.showInputBar) {
		return;
	}

	if (canSend) {
		if (!emojiOpen && layout.showReplyBar) {
			drawRoundedRect(layout.replyX, layout.replyY, 0.54f, layout.replyW, layout.replyH, 8.0f,
			                ScreenManager::colorBackgroundLight());
			float textX = layout.replyX + 8.0f;
			C3D_Tex *arrowTex = UI::ImageManager::getInstance().getLocalImage("romfs:/discord-icons/curve.png");
			if (arrowTex) {
				float arrowSize = 10.0f;
				Tex3DS_SubTexture subtex = {(u16)arrowTex->width, (u16)arrowTex->height, 0.0f, 1.0f, 1.0f, 0.0f};
				C2D_Image img = {arrowTex, &subtex};
				C2D_ImageTint tint;
				C2D_PlainImageTint(&tint, ScreenManager::colorTextMuted(), 1.0f);
				C2D_DrawImageAt(img, textX, layout.replyY + 6.0f, 0.55f, &tint, arrowSize / arrowTex->width,
				                arrowSize / arrowTex->height);
				textX += arrowSize + 5.0f;
			}
			std::string replyLabel = Core::I18n::format(TR("message.replying_to"), replyingToAuthorName);
			float maxLabelW = std::max(20.0f, layout.replyCancelX - textX - 4.0f);
			drawRichText(textX, layout.replyY + 5.0f, 0.55f, 0.38f, 0.38f, ScreenManager::colorTextMuted(),
			             getTruncatedRichText(replyLabel, maxLabelW, 0.38f, 0.38f));

			std::string xGlyph = "\u00D7";
			float xw = measureText(xGlyph, 0.44f, 0.44f);
			float cx = layout.replyCancelX + layout.replyCancelW / 2.0f;
			drawText(cx - xw / 2.0f, layout.replyY + 4.0f, 0.55f, 0.44f, 0.44f, ScreenManager::colorTextMuted(),
			         xGlyph);
		}

		drawRoundedRect(layout.inputX, layout.inputY, 0.54f, layout.inputW, layout.inputH, 14.0f,
		                ScreenManager::colorInput());
		auto draftIt = channelDrafts.find(channelId);
		bool hasDraft = draftIt != channelDrafts.end() && !draftIt->second.empty();
		if (hasDraft) {
			if (layout.expanded && !layout.wrappedDraftLines.empty()) {
				for (size_t i = 0; i < layout.wrappedDraftLines.size(); i++) {
					drawRichText(layout.inputX + 10.0f, layout.inputY + COMPOSER_PAD_Y + i * COMPOSER_LINE_H, 0.55f,
					             COMPOSER_TEXT_SCALE, COMPOSER_TEXT_SCALE, ScreenManager::colorText(),
					             layout.wrappedDraftLines[i]);
				}
			} else {
				std::string display = tailTruncateRichText(draftIt->second, layout.textMaxW, COMPOSER_TEXT_SCALE);
				drawRichText(layout.inputX + 10.0f, layout.inputY + 7.5f, 0.55f, COMPOSER_TEXT_SCALE,
				             COMPOSER_TEXT_SCALE, ScreenManager::colorText(), display);
			}
		} else {
			std::string hintKey = isReplying() ? TR("common.reply_hint") : TR("common.message_hint");
			std::string hint = getTruncatedText(hintKey, layout.textMaxW, COMPOSER_TEXT_SCALE, COMPOSER_TEXT_SCALE);
			drawText(layout.inputX + 10.0f, layout.inputY + 7.5f, 0.55f, COMPOSER_TEXT_SCALE, COMPOSER_TEXT_SCALE,
			         ScreenManager::colorTextMuted(), hint);
		}

		if (layout.showExpandBtn) {
			drawComposerChevron(layout.expandX + layout.expandW * 0.5f, layout.expandY + layout.expandH * 0.5f, 0.55f,
			                    !layout.expanded, ScreenManager::colorTextMuted());
		}

		if (layout.showEmojiToggle) {
			float cx = layout.emojiX + layout.emojiW / 2.0f;
			float cy = layout.emojiY + layout.emojiH / 2.0f;
			if (emojiOpen) {
				float badge = 22.0f;
				drawRoundedRect(cx - badge / 2.0f, cy - badge / 2.0f, 0.55f, badge, badge, badge / 2.0f,
				                ScreenManager::colorSelection());
			}
			C3D_Tex *tex = UI::ImageManager::getInstance().getLocalImage("romfs:/discord-icons/reaction.png");
			if (tex) {
				float iconSize = emojiOpen ? 15.0f : 17.0f;
				Tex3DS_SubTexture subtex = {(u16)tex->width, (u16)tex->height, 0.0f, 1.0f, 1.0f, 0.0f};
				C2D_Image img = {tex, &subtex};
				C2D_ImageTint tint;
				C2D_PlainImageTint(&tint, emojiOpen ? ScreenManager::colorWhite() : ScreenManager::colorTextMuted(),
				                   1.0f);
				C2D_DrawImageAt(img, cx - iconSize / 2.0f, cy - iconSize / 2.0f, emojiOpen ? 0.56f : 0.55f, &tint,
				                iconSize / tex->width, iconSize / tex->height);
			}
		}

		if (layout.showSendBtn) {
			drawRoundedRect(layout.sendX, layout.sendY, 0.54f, layout.sendW, layout.sendH, 14.0f,
			                ScreenManager::colorSelection());
			C3D_Tex *sendTex = UI::ImageManager::getInstance().getLocalImage("romfs:/discord-icons/send.png");
			if (sendTex) {
				float iconSize = 14.0f;
				Tex3DS_SubTexture subtex = {(u16)sendTex->width, (u16)sendTex->height, 0.0f, 1.0f, 1.0f, 0.0f};
				C2D_Image img = {sendTex, &subtex};
				C2D_ImageTint tint;
				C2D_PlainImageTint(&tint, ScreenManager::colorWhite(), 1.0f);
				C2D_DrawImageAt(img, layout.sendX + (layout.sendW - iconSize) / 2.0f - 0.5f,
				                layout.sendY + (layout.sendH - iconSize) / 2.0f, 0.55f, &tint,
				                iconSize / sendTex->width, iconSize / sendTex->height);
			}
		}
	} else {
		drawRoundedRect(layout.inputX, layout.inputY, 0.54f, layout.inputW, layout.inputH, 14.0f,
		                ScreenManager::colorBackground());
		std::string ro = getTruncatedText(TR("message.read_only"), layout.textMaxW, 0.40f, 0.40f);
		drawText(layout.inputX + 10.0f, layout.inputY + 8.0f, 0.55f, 0.40f, 0.40f, ScreenManager::colorTextMuted(),
		         ro);
	}
}

bool MessageScreen::handleComposerTouch(const touchPosition &touch, const BottomLayout &layout, bool emojiOpen,
                                        std::unique_lock<std::recursive_mutex> &clientLock,
                                        std::unique_lock<std::recursive_mutex> &updateLock) {
	if (!layout.showInputBar) {
		return false;
	}
	auto isTouched = [&](float x, float y, float w, float h) {
		return touch.px >= x && touch.px <= x + w && touch.py >= y && touch.py <= y + h;
	};

	if (!emojiOpen && layout.showReplyBar) {
		if (isTouched(layout.replyCancelX, layout.replyCancelY, layout.replyCancelW, layout.replyCancelH)) {
			clearReply();
			return true;
		}
		if (isTouched(layout.replyX, layout.replyY, layout.replyW, layout.replyH)) {
			return true;
		}
	}

	if (layout.showSendBtn && isTouched(layout.sendX, layout.sendY, layout.sendW, layout.sendH)) {
		auto it = channelDrafts.find(channelId);
		if (it != channelDrafts.end()) {
			std::string draft = it->second;
			if (sendMessageText(draft) && emojiOpen) {
				bottomMode = BottomScreenMode::TOPIC;
			}
		}
		return true;
	}

	if (layout.showEmojiToggle && isTouched(layout.emojiX, layout.emojiY, layout.emojiW, layout.emojiH)) {
		if (emojiOpen) {
			bottomMode = BottomScreenMode::TOPIC;
		} else {
			openEmojiPicker(EmojiPicker::Mode::INPUT);
		}
		return true;
	}

	if (layout.showExpandBtn && isTouched(layout.expandX, layout.expandY, layout.expandW, layout.expandH)) {
		composerExpanded = !composerExpanded;
		Utils::requestRedraw();
		return true;
	}

	if (canSendCached && isTouched(layout.inputX, layout.inputY, layout.inputW, layout.inputH)) {
		updateLock.unlock();
		clientLock.unlock();
		openKeyboard();
		clientLock.lock();
		updateLock.lock();
		return true;
	}

	return false;
}

void MessageScreen::renderHeaderCallButton(const BottomLayout &layout) {
	if (!layout.showCallBtn) {
		return;
	}

	drawRoundedRect(layout.callX, layout.callY, 0.50f, layout.callSize, layout.callSize, 8.0f,
	                ScreenManager::colorBackgroundLight());

	C3D_Tex *callTex = UI::ImageManager::getInstance().getLocalImage("romfs:/discord-icons/phone-call.png");
	if (callTex) {
		float iconSize = 16.0f;
		Tex3DS_SubTexture subtex = {(u16)callTex->width, (u16)callTex->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image img = {callTex, &subtex};
		C2D_ImageTint tint;
		C2D_PlainImageTint(&tint, ScreenManager::colorText(), 1.0f);
		C2D_DrawImageAt(img, layout.callX + (layout.callSize - iconSize) / 2.0f,
		                layout.callY + (layout.callSize - iconSize) / 2.0f, 0.51f, &tint, iconSize / callTex->width,
		                iconSize / callTex->height);
	}
}

std::vector<Discord::VoiceParticipant> MessageScreen::callParticipants() const {
	return VoiceControls::getActiveParticipants(channelId);
}

void MessageScreen::renderDmProfile(float y, float maxBottomY) {
	Discord::DiscordClient &client = Discord::DiscordClient::getInstance();
	Discord::Channel channel = client.getChannel(channelId);
	if (channel.recipients.empty()) {
		return;
	}
	const Discord::User &user = channel.recipients[0];
	Discord::UserProfile profile = client.getUserProfile(user.id);

	float infoY = y;
	std::string handle = "@" + user.username;
	drawText(10.0f, infoY, 0.5f, 0.45f, 0.45f, ScreenManager::colorText(), handle);
	if (user.bot) {
		float handleW = UI::measureText(handle, 0.45f, 0.45f);
		drawText(10.0f + handleW + 6.0f, infoY + 1.0f, 0.5f, 0.35f, 0.35f, ScreenManager::colorSelection(),
		         TR("profile.bot"));
	}
	infoY += 16.0f;

	Discord::UserPresence presence = client.getUserPresence(user.id);
	C3D_Tex *statTex = UI::ImageManager::getInstance().getLocalImage(dmStatusIconPath(presence));
	float statusTextX = 10.0f;
	if (statTex) {
		float sSize = 10.0f;
		Tex3DS_SubTexture sSub = {(u16)statTex->width, (u16)statTex->height, 0.0f, 1.0f, 1.0f, 0.0f};
		C2D_Image sImg = {statTex, &sSub};
		C2D_DrawImageAt(sImg, 10.0f, infoY + 1.0f, 0.5f, nullptr, sSize / statTex->width, sSize / statTex->height);
		statusTextX += sSize + 5.0f;
	}
	drawText(statusTextX, infoY, 0.5f, 0.38f, 0.38f, ScreenManager::colorTextMuted(), dmStatusLabel(presence.status));
	infoY += 15.0f;

	if (!profile.pronouns.empty()) {
		drawText(10.0f, infoY, 0.5f, 0.38f, 0.38f, ScreenManager::colorTextMuted(), profile.pronouns);
		infoY += 15.0f;
	}

	infoY += 4.0f;

	if (!profile.bio.empty()) {
		auto bioLayout = UI::MarkdownRenderer::get(profile.bio, 300.0f, 0.4f, 13.0f / 0.4f);
		float contentHeight = UI::MarkdownRenderer::heightOf(*bioLayout, -1) + 8.0f;

		float bioStartY = infoY;
		float viewHeight = std::max(0.0f, maxBottomY - bioStartY);
		float maxScroll = std::max(0.0f, contentHeight - viewHeight);
		bottomScrollY = std::clamp(bottomScrollY, 0.0f, maxScroll);
		UI::drawScrollbar(maxScroll, bottomScrollY, bioStartY, viewHeight);

		infoY -= bottomScrollY;
		UI::MarkdownRenderer::draw(*bioLayout, 10.0f, infoY, 0.4f, ScreenManager::colorText(), -1);
		infoY += UI::MarkdownRenderer::heightOf(*bioLayout, -1) + 8.0f;
	}

	time_t created = MessageUtils::snowflakeToTimestamp(user.id);
	if (created > 0) {
		std::string since = MessageUtils::getLocalDateString(MessageUtils::getISOTimestamp(created));
		drawText(10.0f, infoY, 0.4f, 0.35f, 0.35f, ScreenManager::colorTextMuted(),
		         Core::I18n::format(TR("profile.member_since"), since));
	}
}

void MessageScreen::renderCallParticipants(float y, const std::vector<Discord::VoiceParticipant> &participants,
                                           int maxRows) {
	VoiceControls::drawParticipantList(y, participants, maxRows);
}

bool MessageScreen::isCallableChannel() const {
	if (channelType == 1 || channelType == 3) {
		Discord::Channel ch = Discord::DiscordClient::getInstance().getChannel(channelId);
		return ch.recipients.empty() || !ch.recipients[0].bot;
	}
	if (channelType == 2 || channelType == 13) {
		return true;
	}
	return false;
}

bool MessageScreen::isCallActive() const {
	Discord::VoiceClient &voice = Discord::VoiceClient::getInstance();
	return voice.getState() != Discord::VoiceState::DISCONNECTED;
}

void MessageScreen::startCall() {
	bool ongoing = !callParticipants().empty();
	std::string guild = Discord::DiscordClient::getInstance().getGuildIdFromChannel(channelId);
	if (guild.empty()) {
		guild = "DM";
	}
	Discord::VoiceClient::getInstance().connect(guild, channelId, !ongoing);
}

std::unordered_set<std::string> MessageScreen::getVisibleTwemojis() {
	std::unordered_set<std::string> visible;
	std::lock_guard<std::recursive_mutex> lock(messageMutex);

	const float SCREEN_HEIGHT = 240.0f;
	float yOffset = std::max(0.0f, SCREEN_HEIGHT - totalContentHeight);
	float yStart = -currentScrollY + yOffset;
	const float MARGIN = 10.0f;
	const float TOP_MARGIN = 30.0f;

	for (size_t i = 0; i < messages.size(); i++) {
		if (i >= messagePositions.size() || i >= messageHeights.size()) {
			break;
		}

		float msgY = yStart + messagePositions[i];
		float msgH = messageHeights[i];

		if (msgY + msgH < -TOP_MARGIN || msgY > SCREEN_HEIGHT + MARGIN) {
			continue;
		}

		const auto &msg = messages[i];

		for (size_t cursor = 0; cursor < msg.content.length();) {
			if (Utils::Utf8::isEmojiStart(msg.content, cursor)) {
				visible.insert(Utils::Utf8::utf8ToHex(Utils::Utf8::getEmojiSequence(msg.content, cursor)));
			} else {
				Utils::Utf8::decodeNext(msg.content, cursor);
			}
		}

		for (const auto &r : msg.reactions) {
			if (r.emoji.id.empty()) {
				visible.insert(Utils::Utf8::utf8ToHex(r.emoji.name));
			}
		}
	}

	// Keep draft Twemojis loaded while switching emoji picker categories.
	auto draftIt = channelDrafts.find(channelId);
	if (draftIt != channelDrafts.end()) {
		const std::string &draft = draftIt->second;
		for (size_t cursor = 0; cursor < draft.length();) {
			if (Utils::Utf8::isEmojiStart(draft, cursor)) {
				visible.insert(Utils::Utf8::utf8ToHex(Utils::Utf8::getEmojiSequence(draft, cursor)));
			} else {
				Utils::Utf8::decodeNext(draft, cursor);
			}
		}
	}
	return visible;
}

void MessageScreen::catchUpMessages() {
	if (channelId.empty()) {
		return;
	}

	Discord::DiscordClient::getInstance().fetchMessagesAsync(
	    channelId, 50, [this, token = aliveToken](const std::vector<Discord::Message> &fetched) {
		    if (!*token || fetched.empty()) {
			    return;
		    }

		    std::lock_guard<std::recursive_mutex> lock(messageMutex);
		    if (!*token) {
			    return;
		    }

		    std::string latestRealId = getLatestRealMessageId();

		    if (latestRealId.empty()) {

			    replaceHistory(fetched);
			    rebuildLayoutCache();
			    return;
		    }

		    int foundIndex = -1;
		    for (size_t i = 0; i < fetched.size(); i++) {
			    if (fetched[i].id == latestRealId) {
				    foundIndex = i;
				    break;
			    }
		    }

		    bool addedAny = false;
		    if (foundIndex != -1) {

			    for (int i = foundIndex - 1; i >= 0; i--) {
				    messages.push_back(fetched[i]);
				    addedAny = true;
			    }
		    } else {
			    for (int i = (int)fetched.size() - 1; i >= 0; i--) {
				    if (fetched[i].id > latestRealId) {
					    this->messages.push_back(fetched[i]);
					    addedAny = true;
				    }
			    }
		    }

		    if (addedAny) {
			    Logger::log("[UI] Merged %d new messages from catch-up", addedAny);
			    bool following = followsNewMessages();
			    rebuildLayoutCache();
			    syncScrollAfterRebuild(following, true);
			    if (!following) {
				    showNewMessageIndicator = true;
				    newMessageCount += addedAny;
			    }
		    }
	    });
}

} // namespace UI
