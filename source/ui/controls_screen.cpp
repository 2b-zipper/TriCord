#include "ui/controls_screen.h"
#include "core/config.h"
#include "core/i18n.h"
#include "utils/message_utils.h"
#include <3ds.h>
#include <algorithm>
#include <cmath>

namespace UI {

ControlsScreen::ControlsScreen() {
	categories = {
	    {"controls.cat.general",
	     {
	         {"controls.key.dpad_circle", "controls.desc.navigate"},
	         {"controls.key.a", "controls.desc.confirm"},
	         {"controls.key.b", "controls.desc.back"},
	         {"controls.key.select", "controls.desc.side_menu"},
	         {"controls.key.start", "controls.desc.exit"},
	         {"controls.key.lr", "controls.desc.debug_stats"},
	     }},
	    {"controls.cat.servers",
	     {
	         {"controls.key.dpad", "controls.desc.servers_select"},
	         {"controls.key.a", "controls.desc.servers_open"},
	         {"controls.key.x", "controls.desc.servers_menu"},
	         {"controls.key.b", "controls.desc.servers_back"},
	         {"controls.key.touch", "controls.desc.servers_voice"},
	     }},
	    {"controls.cat.messages",
	     {
	         {"controls.key.dpad_circle", "controls.desc.msg_scroll"},
	         {"controls.key.input_box", "controls.desc.msg_keyboard"},
	         {"controls.key.emoji_icon", "controls.desc.msg_emoji_toggle"},
	         {"controls.key.emoji_tap", "controls.desc.msg_emoji_insert"},
	         {"controls.key.a", "controls.desc.msg_a"},
	         {"controls.key.x", "controls.desc.msg_x"},
	     }},
	    {"controls.cat.menu",
	     {
	         {"controls.key.select_icon", "controls.desc.menu_open"},
	         {"controls.key.a_account", "controls.desc.menu_switch"},
	         {"controls.key.x_account", "controls.desc.menu_delete"},
	         {"controls.key.y_account", "controls.desc.menu_status"},
	     }},
	    {"controls.cat.settings",
	     {
	         {"controls.key.y", "controls.desc.settings_search"},
	         {"controls.key.a", "controls.desc.theme_apply"},
	         {"controls.key.x", "controls.desc.theme_delete"},
	         {"controls.key.y", "controls.desc.theme_update"},
	     }},
	};
}

void ControlsScreen::onEnter() {
	selectedCategory = 0;
	scrollY = 0.0f;
	maxScroll = 0.0f;
}

void ControlsScreen::selectCategory(int index) {
	if (categories.empty()) {
		return;
	}
	int clamped = std::clamp(index, 0, (int)categories.size() - 1);
	if (clamped != selectedCategory) {
		selectedCategory = clamped;
		scrollY = 0.0f;
		maxScroll = 0.0f;
	}
}

void ControlsScreen::update() {
	u32 kDown = hidKeysDown();

	if (kDown & KEY_B) {
		ScreenManager::getInstance().returnToPreviousScreen();
		return;
	}

	int count = (int)categories.size();
	if (count > 0) {
		if (kDown & (KEY_DOWN | KEY_RIGHT | KEY_R)) {
			selectCategory((selectedCategory + 1) % count);
		} else if (kDown & (KEY_UP | KEY_LEFT | KEY_L)) {
			selectCategory((selectedCategory + count - 1) % count);
		}
	}

	if (kDown & KEY_TOUCH) {
		touchPosition touch;
		hidTouchRead(&touch);
		constexpr float cardX = 12.0f;
		constexpr float cardW = 296.0f;
		constexpr float cardH = 34.0f;
		constexpr float cardGap = 6.0f;
		constexpr float startY = 40.0f;
		for (int i = 0; i < count; i++) {
			float y = startY + i * (cardH + cardGap);
			if (touch.px >= cardX && touch.px <= cardX + cardW && touch.py >= y && touch.py <= y + cardH) {
				selectCategory(i);
				break;
			}
		}
	}

	circlePosition circle;
	hidCircleRead(&circle);
	if (std::abs(circle.dy) > 25 && maxScroll > 0.0f) {
		scrollY -= (float)circle.dy * 0.06f;
		scrollY = std::clamp(scrollY, 0.0f, maxScroll);
	}
}

void ControlsScreen::renderTop(C3D_RenderTarget *target) {
	C2D_SceneBegin(target);
	C2D_TargetClear(target, ScreenManager::colorBackground());

	if (categories.empty()) {
		return;
	}

	const auto &cat = categories[selectedCategory];

	constexpr float headerH = 32.0f;
	constexpr float cardX = 12.0f;
	constexpr float cardW = TOP_SCREEN_WIDTH - 24.0f;
	constexpr float padX = 12.0f;
	constexpr float keyScale = 0.36f;
	constexpr float descScale = 0.41f;
	constexpr float lineH = 14.0f;
	constexpr float badgeH = 20.0f;
	constexpr float minRowH = 30.0f;

	float badgeColW = 54.0f;
	for (const auto &e : cat.entries) {
		std::string keyStr = TR(e.keyId);
		badgeColW = std::max(badgeColW, measureText(keyStr, keyScale, keyScale) + 12.0f);
	}
	badgeColW = std::min(badgeColW, 136.0f);

	float descX = cardX + padX + badgeColW + 10.0f;
	float descMaxW = cardX + cardW - padX - descX;

	struct RowLayout {
		std::string keyText;
		std::vector<std::string> descLines;
		float height;
	};
	std::vector<RowLayout> rows;
	rows.reserve(cat.entries.size());

	float cardH = 0.0f;
	for (const auto &e : cat.entries) {
		RowLayout row;
		row.keyText = getTruncatedText(TR(e.keyId), badgeColW - 8.0f, keyScale, keyScale);
		row.descLines = MessageUtils::wrapText(TR(e.descId), descMaxW, descScale);
		if (row.descLines.empty()) {
			row.descLines.push_back("");
		}
		float textH = row.descLines.size() * lineH;
		row.height = std::max(minRowH, textH + 12.0f);
		cardH += row.height;
		rows.push_back(std::move(row));
	}

	float viewTop = headerH + 8.0f;
	float viewH = TOP_SCREEN_HEIGHT - viewTop - 8.0f;
	maxScroll = std::max(0.0f, cardH - viewH);
	scrollY = std::clamp(scrollY, 0.0f, maxScroll);

	float cardY = viewTop - scrollY;
	drawRoundedRect(cardX, cardY, 0.2f, cardW, cardH, 10.0f, ScreenManager::colorBackgroundDark());

	float rowY = cardY;
	for (size_t i = 0; i < rows.size(); i++) {
		const auto &row = rows[i];

		float badgeW = std::clamp(measureText(row.keyText, keyScale, keyScale) + 12.0f, 36.0f, badgeColW);
		float badgeY = rowY + (row.height - badgeH) / 2.0f;
		drawRoundedRect(cardX + padX, badgeY, 0.3f, badgeW, badgeH, 6.0f, ScreenManager::colorBackgroundLight());
		float kw = measureText(row.keyText, keyScale, keyScale);
		drawText(cardX + padX + (badgeW - kw) / 2.0f, badgeY + 4.5f, 0.35f, keyScale, keyScale,
		         ScreenManager::colorText(), row.keyText);

		float textH = row.descLines.size() * lineH;
		float lineY = rowY + (row.height - textH) / 2.0f + 1.0f;
		for (const auto &line : row.descLines) {
			drawText(descX, lineY, 0.35f, descScale, descScale, ScreenManager::colorText(), line);
			lineY += lineH;
		}

		if (i + 1 < rows.size()) {
			C2D_DrawRectSolid(cardX + padX, rowY + row.height - 1.0f, 0.3f, cardW - padX * 2.0f, 1.0f,
			                  ScreenManager::colorSeparator());
		}
		rowY += row.height;
	}

	if (maxScroll > 0.0f) {
		float barX = TOP_SCREEN_WIDTH - 6.0f;
		float thumbH = std::max(16.0f, viewH * (viewH / (viewH + maxScroll)));
		float thumbY = viewTop + (scrollY / maxScroll) * (viewH - thumbH);
		drawRoundedRect(barX, thumbY, 0.6f, 3.0f, thumbH, 1.5f, ScreenManager::colorTextMuted());
	}

	C2D_DrawRectSolid(0.0f, 0.0f, 0.5f, TOP_SCREEN_WIDTH, headerH, ScreenManager::colorHeaderGlass());
	C2D_DrawRectSolid(0.0f, headerH, 0.55f, TOP_SCREEN_WIDTH, 1.0f, ScreenManager::colorSeparator());

	drawText(14.0f, 8.0f, 0.6f, 0.52f, 0.52f, ScreenManager::colorText(), TR(cat.titleId));

	std::string page = std::to_string(selectedCategory + 1) + " / " + std::to_string(categories.size());
	float pageW = measureText(page, 0.42f, 0.42f);
	drawText(TOP_SCREEN_WIDTH - 14.0f - pageW, 10.0f, 0.6f, 0.42f, 0.42f, ScreenManager::colorTextMuted(), page);
}

void ControlsScreen::renderBottom(C3D_RenderTarget *target) {
	C2D_SceneBegin(target);
	C2D_TargetClear(target, ScreenManager::colorBackgroundDark());

	drawText(35.0f, 8.5f, 0.5f, 0.55f, 0.55f, ScreenManager::colorText(), TR("controls.title"));
	C2D_DrawRectSolid(10.0f, 32.0f, 0.5f, BOTTOM_SCREEN_WIDTH - 20.0f, 1.0f, ScreenManager::colorSeparator());

	constexpr float cardX = 12.0f;
	constexpr float cardW = BOTTOM_SCREEN_WIDTH - 24.0f;
	constexpr float cardH = 34.0f;
	constexpr float cardGap = 6.0f;
	constexpr float startY = 40.0f;

	for (size_t i = 0; i < categories.size(); i++) {
		bool isSelected = ((int)i == selectedCategory);
		float y = startY + (float)i * (cardH + cardGap);

		u32 bg = isSelected ? ScreenManager::colorSelection() : ScreenManager::colorBackgroundLight();
		u32 fg = isSelected ? ScreenManager::colorWhite() : ScreenManager::colorText();
		u32 sub = isSelected ? ScreenManager::colorWhite() : ScreenManager::colorTextMuted();

		drawRoundedRect(cardX, y, 0.4f, cardW, cardH, 8.0f, bg);

		std::string title = TR(categories[i].titleId);
		std::string countStr = std::to_string(categories[i].entries.size());
		float countW = measureText(countStr, 0.40f, 0.40f);
		drawText(cardX + cardW - 14.0f - countW, y + 10.0f, 0.5f, 0.40f, 0.40f, sub, countStr);

		float maxTitleW = cardW - 36.0f - countW;
		drawText(cardX + 12.0f, y + 9.0f, 0.5f, 0.46f, 0.46f, fg,
		         getTruncatedText(title, maxTitleW, 0.46f, 0.46f));
	}
}

} // namespace UI
