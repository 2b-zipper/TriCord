#include "ui/settings_screen.h"
#include "core/config.h"
#include "core/i18n.h"
#include "discord/avatar_cache.h"
#include "log.h"
#include "ui/screen_manager.h"
#include "utils/message_utils.h"
#include <3ds.h>
#include <algorithm>

namespace UI {

namespace {

constexpr float HEADER_H = 26.0f;
constexpr float LIST_TOP = HEADER_H + 8.0f;
constexpr float CARD_X = 12.0f;
constexpr float CARD_W = 372.0f;
constexpr float CARD_RADIUS = 10.0f;
constexpr float ROW_H = 32.0f;
constexpr float SECTION_HEADER_H = 18.0f;
constexpr float SECTION_GAP = 10.0f;
constexpr float LIST_BOTTOM_PAD = 10.0f;

constexpr float POPUP_W = 248.0f;
constexpr float POPUP_HEADER_H = 38.0f;
constexpr float POPUP_ROW_H = 28.0f;
constexpr float POPUP_FOOTER_PAD = 10.0f;
constexpr int POPUP_MAX_VISIBLE = 5;

constexpr float SEARCH_BAR_X = 8.0f;
constexpr float SEARCH_BAR_Y = 204.0f;
constexpr float SEARCH_BAR_W = 304.0f;
constexpr float SEARCH_BAR_H = 28.0f;
constexpr float SEARCH_BAR_R = 14.0f;
constexpr float SEARCH_CLEAR_X = 284.0f;

u32 withAlpha(u32 color, u8 alpha) { return (color & 0x00FFFFFFu) | (static_cast<u32>(alpha) << 24); }

u32 blendOpaque(u32 base, u32 top, float alpha) {
	alpha = std::clamp(alpha, 0.0f, 1.0f);
	auto mix = [alpha](u8 c1, u8 c2) -> u8 { return static_cast<u8>(c1 + (c2 - c1) * alpha + 0.5f); };
	u8 r = mix((base >> 0) & 0xFF, (top >> 0) & 0xFF);
	u8 g = mix((base >> 8) & 0xFF, (top >> 8) & 0xFF);
	u8 b = mix((base >> 16) & 0xFF, (top >> 16) & 0xFF);
	return C2D_Color32(r, g, b, 255);
}

void drawChevronRight(float cx, float cy, float z, float size, u32 color) {
	C2D_DrawLine(cx - size * 0.5f, cy - size, color, cx + size * 0.5f, cy, color, 1.5f, z);
	C2D_DrawLine(cx + size * 0.5f, cy, color, cx - size * 0.5f, cy + size, color, 1.5f, z);
}

void drawChevronLeft(float cx, float cy, float z, float size, u32 color) {
	C2D_DrawLine(cx + size * 0.5f, cy - size, color, cx - size * 0.5f, cy, color, 1.5f, z);
	C2D_DrawLine(cx - size * 0.5f, cy, color, cx + size * 0.5f, cy + size, color, 1.5f, z);
}

void drawToggleSwitch(float x, float y, float z, float w, float h, bool isOn, u32 cardBg, u32 mutedCol) {
	u32 trackColor = isOn ? ScreenManager::colorSelection() : blendOpaque(cardBg, mutedCol, 0.45f);
	drawRoundedRect(x, y, z, w, h, h / 2.0f, trackColor);
	float knobSize = 14.0f;
	float pad = (h - knobSize) / 2.0f;
	float knobX = isOn ? (x + w - knobSize - pad) : (x + pad);
	drawCircle(knobX + knobSize / 2.0f, y + h / 2.0f, z + 0.01f, knobSize / 2.0f, ScreenManager::colorWhite());
}

std::string toLowerCopy(const std::string &src) {
	std::string out = src;
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
	return out;
}

} // namespace

SettingsScreen::SettingsScreen()
    : selectedIndex(0), scrollY(0.0f), contentHeight(0.0f), repeatTimer(0), lastKey(0), isDeveloperMode(false),
      popupActive(false), popupSelectedIndex(0), activePopupItem(nullptr), popupScrollOffset(0) {}

SettingsScreen::~SettingsScreen() {}

void SettingsScreen::onEnter() {
	Logger::log("[SettingsScreen] Entered");
	activePopupItem = nullptr;
	popupActive = false;
	allItems.clear();

	// GENERAL
	allItems.push_back({TR("settings.section.general"), "", SettingItemType::SECTION_HEADER});

	SettingItem language;
	language.label = TR("settings.language");
	language.description = TR("settings.desc.language");
	language.type = SettingItemType::INTEGER;
	std::string langCode = Config::getInstance().getLanguage();
	language.value = (langCode == "ja_JP")   ? 1
	                 : (langCode == "fr_FR") ? 2
	                 : (langCode == "es_ES") ? 3
	                 : (langCode == "it_IT") ? 4
	                 : (langCode == "de_DE") ? 5
	                 : (langCode == "pl_PL") ? 6
	                 : (langCode == "pt_BR") ? 7
	                 : (langCode == "zh_CN") ? 8
	                                         : 0;
	language.min = 0;
	language.max = 8;
	language.valueFormatter = [](int val) {
		if (val == 1) {
			return "日本語";
		}
		if (val == 2) {
			return "Français";
		}
		if (val == 3) {
			return "Español";
		}
		if (val == 4) {
			return "Italiano";
		}
		if (val == 5) {
			return "Deutsch";
		}
		if (val == 6) {
			return "Polski";
		}
		if (val == 7) {
			return "Português (Brasil)";
		}
		if (val == 8) {
			return "简体中文";
		}
		return "English";
	};
	language.onUpdate = [this](int val) {
		std::string newLang = (val == 1)   ? "ja_JP"
		                      : (val == 2) ? "fr_FR"
		                      : (val == 3) ? "es_ES"
		                      : (val == 4) ? "it_IT"
		                      : (val == 5) ? "de_DE"
		                      : (val == 6) ? "pl_PL"
		                      : (val == 7) ? "pt_BR"
		                      : (val == 8) ? "zh_CN"
		                                   : "en_US";
		Config::getInstance().setLanguage(newLang);
		ScreenManager::getInstance().getHamburgerMenu().refreshStrings();
		this->scheduleRefresh = true;
	};
	allItems.push_back(language);

	SettingItem timezone;
	timezone.label = TR("settings.timezone");
	timezone.description = TR("settings.desc.timezone");
	timezone.type = SettingItemType::STEPPER;
	timezone.value = Config::getInstance().getTimezoneOffset();
	timezone.min = -12;
	timezone.max = 14;
	timezone.valueFormatter = [](int val) {
		std::string s = (val >= 0 ? "+" : "") + std::to_string(val);
		if (val == 0) {
			s += " (UTC/GMT)";
		} else if (val == 1) {
			s += " (CET)";
		} else if (val == -5) {
			s += " (EST)";
		} else if (val == -6) {
			s += " (CST)";
		} else if (val == -8) {
			s += " (PST)";
		} else if (val == 5) {
			s += " (IST)";
		} else if (val == 9) {
			s += " (JST/KST)";
		} else if (val == 10) {
			s += " (AEST)";
		}
		return s;
	};
	timezone.onUpdate = [](int val) { Config::getInstance().setTimezoneOffset(val); };
	allItems.push_back(timezone);

	// APPEARANCE
	allItems.push_back({TR("settings.section.appearance"), "", SettingItemType::SECTION_HEADER});

	SettingItem theme;
	theme.label = TR("settings.theme");
	theme.description = TR("settings.desc.theme");
	theme.type = SettingItemType::STEPPER;
	theme.value = Config::getInstance().getThemeType();
	theme.min = 0;
	theme.max = 1;
	theme.valueFormatter = [](int val) {
		if (val == 0) {
			return TR("settings.theme.dark");
		}
		return TR("settings.theme.light");
	};
	theme.onUpdate = [](int val) { Config::getInstance().setThemeType(val); };
	allItems.push_back(theme);

	SettingItem customThemeManager;
	customThemeManager.label = TR("settings.manage_themes");
	customThemeManager.description = TR("settings.desc.manage_themes");
	customThemeManager.type = SettingItemType::ACTION;
	customThemeManager.valueFormatter = [](int) {
		if (Config::getInstance().isCustomThemeEnabled()) {
			return Config::getInstance().getSelectedThemeName();
		}
		return std::string("");
	};
	customThemeManager.action = []() { ScreenManager::getInstance().pushScreen(ScreenType::THEME_MANAGER); };
	allItems.push_back(customThemeManager);

	SettingItem showAvatars;
	showAvatars.label = TR("settings.show_avatars");
	showAvatars.description = TR("settings.desc.show_avatars");
	showAvatars.type = SettingItemType::TOGGLE;
	showAvatars.value = Config::getInstance().isShowAvatarsEnabled() ? 1 : 0;
	showAvatars.min = 0;
	showAvatars.max = 1;
	showAvatars.valueFormatter = [](int val) { return (val == 1) ? TR("common.enabled") : TR("common.disabled"); };
	showAvatars.onUpdate = [](int val) {
		Config::getInstance().setShowAvatarsEnabled(val == 1);
		Discord::AvatarCache::getInstance().clear();
	};
	allItems.push_back(showAvatars);

	SettingItem showIcons;
	showIcons.label = TR("settings.show_server_icons");
	showIcons.description = TR("settings.desc.show_server_icons");
	showIcons.type = SettingItemType::TOGGLE;
	showIcons.value = Config::getInstance().isShowServerIconsEnabled() ? 1 : 0;
	showIcons.min = 0;
	showIcons.max = 1;
	showIcons.valueFormatter = [](int val) { return (val == 1) ? TR("common.enabled") : TR("common.disabled"); };
	showIcons.onUpdate = [](int val) {
		Config::getInstance().setShowServerIconsEnabled(val == 1);
		Discord::AvatarCache::getInstance().clear();
	};
	allItems.push_back(showIcons);

	SettingItem hiddenChannels;
	hiddenChannels.label = TR("settings.show_hidden_channels");
	hiddenChannels.description = TR("settings.desc.show_hidden_channels");
	hiddenChannels.type = SettingItemType::TOGGLE;
	hiddenChannels.value = Config::getInstance().isShowHiddenChannelsEnabled() ? 1 : 0;
	hiddenChannels.min = 0;
	hiddenChannels.max = 1;
	hiddenChannels.valueFormatter = [](int val) { return (val == 1) ? TR("common.enabled") : TR("common.disabled"); };
	hiddenChannels.onUpdate = [](int val) { Config::getInstance().setShowHiddenChannelsEnabled(val == 1); };
	allItems.push_back(hiddenChannels);

	// CHAT
	allItems.push_back({TR("settings.section.chat"), "", SettingItemType::SECTION_HEADER});

	SettingItem typing;
	typing.label = TR("settings.typing_indicator");
	typing.description = TR("settings.desc.typing_indicator");
	typing.type = SettingItemType::TOGGLE;
	typing.value = Config::getInstance().isTypingIndicatorEnabled() ? 1 : 0;
	typing.min = 0;
	typing.max = 1;
	typing.valueFormatter = [](int val) { return (val == 1) ? TR("common.enabled") : TR("common.disabled"); };
	typing.onUpdate = [](int val) { Config::getInstance().setTypingIndicatorEnabled(val == 1); };
	allItems.push_back(typing);

	SettingItem notificationSound;
	notificationSound.label = TR("settings.notification_sound");
	notificationSound.description = TR("settings.desc.notification_sound");
	notificationSound.type = SettingItemType::TOGGLE;
	notificationSound.value = Config::getInstance().isNotificationSoundEnabled() ? 1 : 0;
	notificationSound.min = 0;
	notificationSound.max = 1;
	notificationSound.valueFormatter = [](int val) {
		return (val == 1) ? TR("common.enabled") : TR("common.disabled");
	};
	notificationSound.onUpdate = [](int val) { Config::getInstance().setNotificationSoundEnabled(val == 1); };
	allItems.push_back(notificationSound);

	SettingItem inAppNotifications;
	inAppNotifications.label = TR("settings.in_app_notifications");
	inAppNotifications.description = TR("settings.desc.in_app_notifications");
	inAppNotifications.type = SettingItemType::TOGGLE;
	inAppNotifications.value = Config::getInstance().isInAppNotificationsEnabled() ? 1 : 0;
	inAppNotifications.min = 0;
	inAppNotifications.max = 1;
	inAppNotifications.valueFormatter = [](int val) {
		return (val == 1) ? TR("common.enabled") : TR("common.disabled");
	};
	inAppNotifications.onUpdate = [](int val) { Config::getInstance().setInAppNotificationsEnabled(val == 1); };
	allItems.push_back(inAppNotifications);

	// DEVELOPER
	SettingItem devSection;
	devSection.label = "Developer Options";
	devSection.type = SettingItemType::SECTION_HEADER;
	devSection.isDeveloper = true;
	allItems.push_back(devSection);

	SettingItem fileLogging;
	fileLogging.label = "Save Logs to File";
	fileLogging.description = "Save debug logs to SD card (sdmc:/3ds/TriCord/tricord.log)";
	fileLogging.type = SettingItemType::TOGGLE;
	fileLogging.value = Config::getInstance().isFileLoggingEnabled() ? 1 : 0;
	fileLogging.min = 0;
	fileLogging.max = 1;
	fileLogging.valueFormatter = [](int val) { return (val == 1) ? TR("common.enabled") : TR("common.disabled"); };
	fileLogging.onUpdate = [](int val) { Config::getInstance().setFileLoggingEnabled(val == 1); };
	fileLogging.isDeveloper = true;
	allItems.push_back(fileLogging);

	refreshVisibleItems();
	ensureSelectionVisible();
}

void SettingsScreen::refreshVisibleItems() {
	visibleItems.clear();
	std::string lowerQuery = toLowerCopy(searchQuery);

	for (auto &item : allItems) {
		if (item.isDeveloper && !isDeveloperMode) {
			continue;
		}

		if (item.type == SettingItemType::SECTION_HEADER) {
			if (lowerQuery.empty()) {
				visibleItems.push_back(&item);
			}
			continue;
		}

		if (!lowerQuery.empty()) {
			std::string lowerLabel = toLowerCopy(item.label);
			std::string lowerDesc = toLowerCopy(item.description);
			if (lowerLabel.find(lowerQuery) == std::string::npos && lowerDesc.find(lowerQuery) == std::string::npos) {
				continue;
			}
		}

		visibleItems.push_back(&item);
	}

	if (visibleItems.empty()) {
		selectedIndex = -1;
	} else {
		selectedIndex = std::clamp(selectedIndex, 0, static_cast<int>(visibleItems.size()) - 1);
		if (visibleItems[selectedIndex]->type == SettingItemType::SECTION_HEADER) {
			int next = selectedIndex + 1;
			while (next < static_cast<int>(visibleItems.size()) &&
			       visibleItems[next]->type == SettingItemType::SECTION_HEADER) {
				next++;
			}
			if (next < static_cast<int>(visibleItems.size())) {
				selectedIndex = next;
			} else {
				int prev = selectedIndex - 1;
				while (prev >= 0 && visibleItems[prev]->type == SettingItemType::SECTION_HEADER) {
					prev--;
				}
				selectedIndex = prev;
			}
		}
	}

	rebuildLayout();
}

void SettingsScreen::rebuildLayout() {
	rowLayouts.assign(visibleItems.size(), RowLayout{});
	cardGroups.clear();

	float y = LIST_TOP;
	int currentGroup = -1;

	for (size_t i = 0; i < visibleItems.size(); i++) {
		const SettingItem *item = visibleItems[i];
		if (item->type == SettingItemType::SECTION_HEADER) {
			if (currentGroup >= 0) {
				cardGroups[currentGroup].cardH = y - cardGroups[currentGroup].cardY;
				y += SECTION_GAP;
			}
			CardGroup g;
			g.title = item->label;
			g.hasTitle = true;
			g.headerY = y;
			y += SECTION_HEADER_H;
			g.cardY = y;
			cardGroups.push_back(g);
			currentGroup = static_cast<int>(cardGroups.size()) - 1;
			rowLayouts[i] = {g.headerY, SECTION_HEADER_H, currentGroup, false, false};
			continue;
		}

		if (currentGroup < 0) {
			CardGroup g;
			g.hasTitle = false;
			g.headerY = y;
			g.cardY = y;
			cardGroups.push_back(g);
			currentGroup = static_cast<int>(cardGroups.size()) - 1;
		}

		bool isFirst = (y == cardGroups[currentGroup].cardY);
		rowLayouts[i] = {y, ROW_H, currentGroup, isFirst, false};
		y += ROW_H;
	}

	if (currentGroup >= 0) {
		cardGroups[currentGroup].cardH = y - cardGroups[currentGroup].cardY;
	}

	for (size_t i = 0; i < visibleItems.size(); i++) {
		if (visibleItems[i]->type == SettingItemType::SECTION_HEADER) {
			continue;
		}
		int g = rowLayouts[i].groupIndex;
		bool isLast = true;
		for (size_t j = i + 1; j < visibleItems.size(); j++) {
			if (visibleItems[j]->type == SettingItemType::SECTION_HEADER) {
				break;
			}
			if (rowLayouts[j].groupIndex == g) {
				isLast = false;
				break;
			}
		}
		rowLayouts[i].isLastInGroup = isLast;
	}

	contentHeight = visibleItems.empty() ? 0.0f : (y + LIST_BOTTOM_PAD - HEADER_H);
	float viewH = TOP_SCREEN_HEIGHT - HEADER_H;
	float maxScroll = std::max(0.0f, contentHeight - viewH);
	scrollY = std::clamp(scrollY, 0.0f, maxScroll);
}

void SettingsScreen::ensureSelectionVisible() {
	if (selectedIndex < 0 || selectedIndex >= static_cast<int>(rowLayouts.size())) {
		return;
	}
	const RowLayout &rl = rowLayouts[selectedIndex];
	float topBound = rl.y - 6.0f;
	if (rl.isFirstInGroup && rl.groupIndex >= 0 && rl.groupIndex < static_cast<int>(cardGroups.size())) {
		const CardGroup &g = cardGroups[rl.groupIndex];
		topBound = g.hasTitle ? (g.headerY - 8.0f) : (rl.y - 8.0f);
	}
	float bottomBound = rl.y + rl.height + (rl.isLastInGroup ? 10.0f : 6.0f);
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

void SettingsScreen::openSearchKeyboard() {
	SwkbdState swkbd;
	swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, -1);
	swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT | SWKBD_DARKEN_TOP_SCREEN);
	swkbdSetValidation(&swkbd, SWKBD_ANYTHING, 0, 0);
	std::string searchHint = TR("common.search");
	std::string cancelLabel = TR("common.cancel");
	std::string initialQuery = searchQuery;
	swkbdSetHintText(&swkbd, searchHint.c_str());
	swkbdSetButton(&swkbd, SWKBD_BUTTON_LEFT, cancelLabel.c_str(), false);
	swkbdSetButton(&swkbd, SWKBD_BUTTON_RIGHT, searchHint.c_str(), true);
	if (!initialQuery.empty()) {
		swkbdSetInitialText(&swkbd, initialQuery.c_str());
	}
	char resultText[256] = {0};
	SwkbdButton button = swkbdInputText(&swkbd, resultText, sizeof(resultText));
	if (button == SWKBD_BUTTON_RIGHT) {
		std::string query(resultText);
		if (query == "devmode" && !isDeveloperMode) {
			isDeveloperMode = true;
			searchQuery.clear();
			ScreenManager::getInstance().showToast("!!! Avoid use without a specific reason !!!");
		} else {
			searchQuery = query;
		}
		selectedIndex = 0;
		scrollY = 0.0f;
		refreshVisibleItems();
		ensureSelectionVisible();
	}
}

void SettingsScreen::clearSearch() {
	if (searchQuery.empty()) {
		return;
	}
	searchQuery.clear();
	selectedIndex = 0;
	scrollY = 0.0f;
	refreshVisibleItems();
	ensureSelectionVisible();
}

void SettingsScreen::onExit() { Logger::log("[SettingsScreen] Exited"); }

void SettingsScreen::update() {
	u32 kDown = hidKeysDown();
	u32 kHeld = hidKeysHeld();

	if (kDown & (KEY_DOWN | KEY_UP)) {
		repeatTimer = 30;
		lastKey = (kDown & KEY_DOWN) ? KEY_DOWN : KEY_UP;
	}
	if (!(kHeld & (KEY_DOWN | KEY_UP))) {
		lastKey = 0;
	}

	u32 moveDir = 0;
	if (kDown & KEY_DOWN) {
		moveDir = KEY_DOWN;
	} else if (kDown & KEY_UP) {
		moveDir = KEY_UP;
	} else if ((kHeld & KEY_DOWN) && (--repeatTimer <= 0)) {
		moveDir = KEY_DOWN;
		repeatTimer = 6;
	} else if ((kHeld & KEY_UP) && (--repeatTimer <= 0)) {
		moveDir = KEY_UP;
		repeatTimer = 6;
	}

	if (popupActive && activePopupItem) {
		if (moveDir & KEY_UP) {
			if (popupSelectedIndex > 0) {
				popupSelectedIndex--;
				if (popupSelectedIndex < popupScrollOffset) {
					popupScrollOffset = popupSelectedIndex;
				}
			}
		} else if (moveDir & KEY_DOWN) {
			int totalOpts = activePopupItem->max - activePopupItem->min + 1;
			if (popupSelectedIndex < totalOpts - 1) {
				popupSelectedIndex++;
				if (popupSelectedIndex >= popupScrollOffset + POPUP_MAX_VISIBLE) {
					popupScrollOffset = popupSelectedIndex - POPUP_MAX_VISIBLE + 1;
				}
			}
		} else if (kDown & KEY_A) {
			activePopupItem->value = popupSelectedIndex + activePopupItem->min;
			if (activePopupItem->onUpdate) {
				activePopupItem->onUpdate(activePopupItem->value);
			}
			popupActive = false;
		} else if (kDown & KEY_B) {
			popupActive = false;
		}
		return;
	}

	if (kDown & KEY_TOUCH) {
		touchPosition touch;
		hidTouchRead(&touch);
		if (touch.px >= SEARCH_BAR_X && touch.px <= SEARCH_BAR_X + SEARCH_BAR_W && touch.py >= SEARCH_BAR_Y &&
		    touch.py <= SEARCH_BAR_Y + SEARCH_BAR_H) {
			if (!searchQuery.empty() && touch.px >= SEARCH_CLEAR_X) {
				clearSearch();
			} else {
				openSearchKeyboard();
			}
			return;
		}
	}

	if (kDown & KEY_Y) {
		openSearchKeyboard();
		return;
	}

	if (kDown & KEY_X) {
		clearSearch();
	}

	if (visibleItems.empty()) {
		if (kDown & KEY_B) {
			if (!searchQuery.empty()) {
				clearSearch();
			} else {
				saveAndExit();
			}
		}
		return;
	}

	if (moveDir & KEY_UP) {
		int next = selectedIndex - 1;
		while (next >= 0 && visibleItems[next]->type == SettingItemType::SECTION_HEADER) {
			next--;
		}
		if (next >= 0) {
			selectedIndex = next;
			ensureSelectionVisible();
		}
	} else if (moveDir & KEY_DOWN) {
		int next = selectedIndex + 1;
		while (next < static_cast<int>(visibleItems.size()) &&
		       visibleItems[next]->type == SettingItemType::SECTION_HEADER) {
			next++;
		}
		if (next < static_cast<int>(visibleItems.size())) {
			selectedIndex = next;
			ensureSelectionVisible();
		}
	}

	if ((kDown & KEY_A) && selectedIndex >= 0) {
		SettingItem *selected = visibleItems[selectedIndex];
		if (selected->type == SettingItemType::INTEGER) {
			popupActive = true;
			activePopupItem = selected;
			popupSelectedIndex = std::clamp(selected->value - selected->min, 0, selected->max - selected->min);
			int totalOpts = selected->max - selected->min + 1;
			popupScrollOffset = std::clamp(popupSelectedIndex - 2, 0, std::max(0, totalOpts - POPUP_MAX_VISIBLE));
		} else if (selected->type == SettingItemType::TOGGLE) {
			selected->value = (selected->value == 1) ? 0 : 1;
			if (selected->onUpdate) {
				selected->onUpdate(selected->value);
			}
		} else if (selected->type == SettingItemType::ACTION) {
			if (selected->action) {
				selected->action();
				return;
			}
		}
	}

	if ((kDown & (KEY_LEFT | KEY_RIGHT)) && selectedIndex >= 0) {
		SettingItem *selected = visibleItems[selectedIndex];
		if (selected->type == SettingItemType::STEPPER) {
			if ((kDown & KEY_RIGHT) && selected->value < selected->max) {
				selected->value++;
				if (selected->onUpdate) {
					selected->onUpdate(selected->value);
				}
			} else if ((kDown & KEY_LEFT) && selected->value > selected->min) {
				selected->value--;
				if (selected->onUpdate) {
					selected->onUpdate(selected->value);
				}
			}
		}
	}

	if (kDown & KEY_B) {
		if (!searchQuery.empty()) {
			clearSearch();
		} else {
			saveAndExit();
			return;
		}
	}

	if (scheduleRefresh) {
		scheduleRefresh = false;
		this->onEnter();
	}
}

void SettingsScreen::renderTop(C3D_RenderTarget *target) {
	u32 canvasBg = ScreenManager::colorBackground();
	u32 cardBg = ScreenManager::colorBackgroundDark();
	u32 selBg = ScreenManager::colorBackgroundLight();
	u32 popupBg = ScreenManager::colorBackground();
	u32 textCol = ScreenManager::colorText();
	u32 mutedCol = ScreenManager::colorTextMuted();
	u32 accentCol = ScreenManager::colorSelection();
	u32 whiteCol = ScreenManager::colorWhite();
	u32 sepCol = withAlpha(ScreenManager::colorSeparator(), 45);

	C2D_TargetClear(target, canvasBg);
	C2D_SceneBegin(target);

	for (const auto &g : cardGroups) {
		if (g.hasTitle) {
			float hy = g.headerY - scrollY;
			if (hy + SECTION_HEADER_H > HEADER_H && hy < TOP_SCREEN_HEIGHT) {
				drawText(CARD_X + 10.0f, hy + 2.0f, 0.25f, 0.38f, 0.38f, mutedCol, g.title);
			}
		}
		float cy = g.cardY - scrollY;
		if (cy + g.cardH > HEADER_H && cy < TOP_SCREEN_HEIGHT && g.cardH > 0.0f) {
			drawRoundedRect(CARD_X, cy, 0.20f, CARD_W, g.cardH, CARD_RADIUS, cardBg);
		}
	}

	for (size_t i = 0; i < visibleItems.size(); i++) {
		const SettingItem *item = visibleItems[i];
		if (item->type == SettingItemType::SECTION_HEADER) {
			continue;
		}
		const RowLayout &rl = rowLayouts[i];
		float ry = rl.y - scrollY;
		if (ry + rl.height <= HEADER_H || ry >= TOP_SCREEN_HEIGHT) {
			continue;
		}

		bool isSelected = (static_cast<int>(i) == selectedIndex);
		if (isSelected) {
			drawRoundedRect(CARD_X + 3.0f, ry + 2.0f, 0.24f, CARD_W - 6.0f, rl.height - 4.0f, 7.0f, selBg);
		}

		bool nextIsSelected = (static_cast<int>(i) + 1 == selectedIndex);
		if (!rl.isLastInGroup && !isSelected && !nextIsSelected) {
			C2D_DrawRectSolid(CARD_X + 14.0f, ry + rl.height - 1.0f, 0.28f, CARD_W - 28.0f, 1.0f, sepCol);
		}

		float rightEdge = CARD_X + CARD_W - 14.0f;
		float labelX = CARD_X + 14.0f;
		float rightReserved = 0.0f;
		float textY = ry + (rl.height - 14.0f) / 2.0f;
		float midY = ry + rl.height / 2.0f;

		std::string valStr = item->valueFormatter ? item->valueFormatter(item->value) : "";

		if (item->type == SettingItemType::TOGGLE) {
			float toggleW = 32.0f;
			float toggleH = 18.0f;
			drawToggleSwitch(rightEdge - toggleW, midY - toggleH / 2.0f, 0.35f, toggleW, toggleH, item->value == 1,
			                 isSelected ? selBg : cardBg, mutedCol);
			rightReserved = toggleW + 10.0f;
		} else if (item->type == SettingItemType::INTEGER) {
			drawChevronRight(rightEdge - 2.0f, midY, 0.35f, 4.0f, mutedCol);
			std::string truncVal = getTruncatedText(valStr, 140.0f, 0.42f, 0.42f);
			float valW = measureText(truncVal, 0.42f, 0.42f);
			drawText(rightEdge - 14.0f - valW, textY + 0.5f, 0.35f, 0.42f, 0.42f, isSelected ? textCol : mutedCol,
			         truncVal);
			rightReserved = valW + 24.0f;
		} else if (item->type == SettingItemType::STEPPER) {
			std::string truncVal = getTruncatedText(valStr, 130.0f, 0.42f, 0.42f);
			float valW = measureText(truncVal, 0.42f, 0.42f);
			float arrowSpace = isSelected ? 12.0f : 0.0f;
			float valRight = rightEdge - arrowSpace;
			if (isSelected && item->value < item->max) {
				drawChevronRight(rightEdge - 2.5f, midY, 0.35f, 4.0f, accentCol);
			}
			drawText(valRight - valW, textY + 0.5f, 0.35f, 0.42f, 0.42f, isSelected ? textCol : mutedCol, truncVal);
			if (isSelected && item->value > item->min) {
				drawChevronLeft(valRight - valW - arrowSpace + 2.5f, midY, 0.35f, 4.0f, accentCol);
			}
			rightReserved = valW + arrowSpace * 2.0f + 10.0f;
		} else if (item->type == SettingItemType::ACTION) {
			drawChevronRight(rightEdge - 2.0f, midY, 0.35f, 4.0f, isSelected ? textCol : mutedCol);
			rightReserved = 14.0f;
			if (!valStr.empty()) {
				std::string truncVal = getTruncatedText(valStr, 120.0f, 0.42f, 0.42f);
				float valW = measureText(truncVal, 0.42f, 0.42f);
				drawText(rightEdge - 14.0f - valW, textY + 0.5f, 0.35f, 0.42f, 0.42f, mutedCol, truncVal);
				rightReserved += valW + 10.0f;
			}
		}

		float maxLabelW = (rightEdge - rightReserved) - labelX;
		std::string label = getTruncatedText(item->label, std::max(20.0f, maxLabelW), 0.44f, 0.44f);
		drawText(labelX, textY, 0.35f, 0.44f, 0.44f, textCol, label);
	}

	if (visibleItems.empty() && !searchQuery.empty()) {
		drawCenteredText(TOP_SCREEN_HEIGHT / 2.0f - 8.0f, 0.35f, 0.48f, 0.48f, mutedCol, "No results found.",
		                 TOP_SCREEN_WIDTH);
	}

	float viewH = TOP_SCREEN_HEIGHT - HEADER_H;
	if (contentHeight > viewH + 1.0f) {
		float maxScroll = contentHeight - viewH;
		float trackY = HEADER_H + 6.0f;
		float trackH = viewH - 12.0f;
		float thumbH = std::max(18.0f, trackH * (viewH / contentHeight));
		float thumbY = trackY + (trackH - thumbH) * std::clamp(scrollY / maxScroll, 0.0f, 1.0f);
		drawRoundedRect(391.0f, thumbY, 0.50f, 3.0f, thumbH, 1.5f, withAlpha(mutedCol, 150));
	}

	C2D_DrawRectSolid(0.0f, 0.0f, 0.65f, TOP_SCREEN_WIDTH, HEADER_H, ScreenManager::colorHeaderGlass());
	C2D_DrawRectSolid(0.0f, HEADER_H - 1.0f, 0.66f, TOP_SCREEN_WIDTH, 1.0f, ScreenManager::colorHeaderBorder());
	drawCenteredText(4.0f, 0.70f, 0.52f, 0.52f, textCol, TR("settings.title"), TOP_SCREEN_WIDTH);

	if (!searchQuery.empty()) {
		std::string tag = getTruncatedText(TR("common.search") + ": " + searchQuery, 128.0f, 0.36f, 0.36f);
		float tagW = measureText(tag, 0.36f, 0.36f) + 12.0f;
		float tagX = TOP_SCREEN_WIDTH - tagW - 10.0f;
		drawRoundedRect(tagX, 5.0f, 0.68f, tagW, 16.0f, 8.0f, blendOpaque(cardBg, accentCol, 0.22f));
		drawText(tagX + 6.0f, 6.5f, 0.70f, 0.36f, 0.36f, accentCol, tag);
	}

	if (popupActive && activePopupItem) {
		drawOverlay(0.80f);

		int totalOpts = activePopupItem->max - activePopupItem->min + 1;
		int visibleOpts = std::min(totalOpts, POPUP_MAX_VISIBLE);
		float pHeight = POPUP_HEADER_H + visibleOpts * POPUP_ROW_H + POPUP_FOOTER_PAD;
		float pX = (TOP_SCREEN_WIDTH - POPUP_W) / 2.0f;
		float pY = (TOP_SCREEN_HEIGHT - pHeight) / 2.0f;

		drawRoundedRect(pX, pY, 0.82f, POPUP_W, pHeight, 12.0f, popupBg);

		std::string title = getTruncatedText(activePopupItem->label, POPUP_W - 28.0f, 0.48f, 0.48f);
		drawCenteredText(pY + 11.0f, 0.86f, 0.48f, 0.48f, textCol, title, TOP_SCREEN_WIDTH);
		C2D_DrawRectSolid(pX + 12.0f, pY + POPUP_HEADER_H - 3.0f, 0.86f, POPUP_W - 24.0f, 1.0f, sepCol);

		float optRight = pX + POPUP_W - (totalOpts > POPUP_MAX_VISIBLE ? 14.0f : 8.0f);
		float optY = pY + POPUP_HEADER_H;
		for (int k = 0; k < visibleOpts; k++) {
			int i = popupScrollOffset + k;
			if (i >= totalOpts) {
				break;
			}
			bool isCursor = (i == popupSelectedIndex);
			bool isCurrent = (i + activePopupItem->min == activePopupItem->value);
			if (isCursor) {
				drawRoundedRect(pX + 8.0f, optY + 1.0f, 0.84f, optRight - (pX + 8.0f), POPUP_ROW_H - 2.0f, 6.0f,
				                accentCol);
			}
			std::string optLabel = activePopupItem->valueFormatter
			                           ? activePopupItem->valueFormatter(i + activePopupItem->min)
			                           : std::to_string(i + activePopupItem->min);
			std::string truncOpt = getTruncatedText(optLabel, optRight - pX - 38.0f, 0.44f, 0.44f);
			u32 tc = isCursor ? whiteCol : textCol;
			drawText(pX + 16.0f, optY + 6.5f, 0.86f, 0.44f, 0.44f, tc, truncOpt);
			if (isCurrent) {
				drawCircle(optRight - 11.0f, optY + POPUP_ROW_H / 2.0f, 0.86f, 3.0f, isCursor ? whiteCol : accentCol);
			}
			optY += POPUP_ROW_H;
		}

		if (totalOpts > POPUP_MAX_VISIBLE) {
			float listH = visibleOpts * POPUP_ROW_H - 4.0f;
			float thumbH = std::max(14.0f, listH * (static_cast<float>(POPUP_MAX_VISIBLE) / totalOpts));
			float maxScroll = static_cast<float>(totalOpts - POPUP_MAX_VISIBLE);
			float thumbY = pY + POPUP_HEADER_H + 2.0f +
			               (listH - thumbH) * (std::clamp(static_cast<float>(popupScrollOffset), 0.0f, maxScroll) /
			                                   maxScroll);
			drawRoundedRect(pX + POPUP_W - 8.0f, thumbY, 0.90f, 3.0f, thumbH, 1.5f, withAlpha(mutedCol, 160));
		}
	}
}

void SettingsScreen::renderBottom(C3D_RenderTarget *target) {
	C2D_TargetClear(target, ScreenManager::colorBackgroundDark());
	C2D_SceneBegin(target);

	if (!visibleItems.empty() && selectedIndex >= 0 && selectedIndex < (int)visibleItems.size()) {
		const auto *item = visibleItems[selectedIndex];

		if (item->type != SettingItemType::SECTION_HEADER) {
			drawText(35.0f, 10.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(), item->label);

			C2D_DrawRectSolid(10, 32, 0.5f, BOTTOM_SCREEN_WIDTH - 20, 1, ScreenManager::colorSeparator());

			if (!item->description.empty()) {
				float descY = 40.0f;
				auto lines = MessageUtils::wrapText(item->description, BOTTOM_SCREEN_WIDTH - 20, 0.5f);
				for (const auto &line : lines) {
					if (descY + 14.0f > SEARCH_BAR_Y - 6.0f) {
						break;
					}
					drawText(10.0f, descY, 0.6f, 0.45f, 0.45f, ScreenManager::colorTextMuted(), line);
					descY += 15.0f;
				}
			}
		}
	} else if (!searchQuery.empty() && visibleItems.empty()) {
		drawText(35.0f, 10.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorText(), TR("settings.title"));
		C2D_DrawRectSolid(10, 32, 0.5f, BOTTOM_SCREEN_WIDTH - 20, 1, ScreenManager::colorSeparator());
		drawCenteredText(105.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), "No results found.",
		                 BOTTOM_SCREEN_WIDTH);
	}

	drawRoundedRect(SEARCH_BAR_X, SEARCH_BAR_Y, 0.54f, SEARCH_BAR_W, SEARCH_BAR_H, SEARCH_BAR_R,
	                ScreenManager::colorInput());
	if (searchQuery.empty()) {
		std::string placeholder = getTruncatedText(TR("common.search") + "...", 284.0f, 0.42f, 0.42f);
		drawText(SEARCH_BAR_X + 10.0f, SEARCH_BAR_Y + 7.5f, 0.55f, 0.42f, 0.42f, ScreenManager::colorTextMuted(),
		         placeholder);
	} else {
		std::string queryText = getTruncatedText(searchQuery, 260.0f, 0.42f, 0.42f);
		drawText(SEARCH_BAR_X + 10.0f, SEARCH_BAR_Y + 7.5f, 0.55f, 0.42f, 0.42f, ScreenManager::colorText(), queryText);

		float clearSize = 20.0f;
		float clearX = 298.0f - clearSize / 2.0f;
		float clearY = 218.0f - clearSize / 2.0f;
		drawRoundedRect(clearX, clearY, 0.55f, clearSize, clearSize, clearSize / 2.0f,
		                ScreenManager::colorBackgroundLight());
		std::string xGlyph = "\u00D7";
		float xw = measureText(xGlyph, 0.44f, 0.44f);
		drawText(298.0f - xw / 2.0f, 210.5f, 0.56f, 0.44f, 0.44f, ScreenManager::colorTextMuted(), xGlyph);
	}
}

void SettingsScreen::saveAndExit() {
	Config::getInstance().saveSettings();
	ScreenManager::getInstance().returnToPreviousScreen();
}

} // namespace UI
