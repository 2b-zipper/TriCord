#ifndef SETTINGS_SCREEN_H
#define SETTINGS_SCREEN_H

#include "ui/screen_manager.h"
#include <functional>
#include <string>
#include <vector>

namespace UI {

enum class SettingItemType { INTEGER, STEPPER, TOGGLE, ACTION, SECTION_HEADER };

struct SettingItem {
	std::string label;
	std::string description;
	SettingItemType type;
	int value = 0;
	int min = 0;
	int max = 0;
	std::function<std::string(int)> valueFormatter;
	std::function<void(int)> onUpdate;
	std::function<void()> action;
	bool isDeveloper = false;
};

class SettingsScreen : public Screen {
  public:
	SettingsScreen();
	virtual ~SettingsScreen();

	void onEnter() override;
	void onExit() override;
	void update() override;
	void renderTop(C3D_RenderTarget *target) override;
	void renderBottom(C3D_RenderTarget *target) override;
	void saveAndExit();

  private:
	struct RowLayout {
		float y = 0.0f;
		float height = 0.0f;
		int groupIndex = -1;
		bool isFirstInGroup = false;
		bool isLastInGroup = false;
	};

	struct CardGroup {
		std::string title;
		bool hasTitle = false;
		float headerY = 0.0f;
		float cardY = 0.0f;
		float cardH = 0.0f;
	};

	std::vector<SettingItem> allItems;
	std::vector<SettingItem *> visibleItems;
	std::vector<RowLayout> rowLayouts;
	std::vector<CardGroup> cardGroups;

	int selectedIndex;
	float scrollY;
	float contentHeight;
	int repeatTimer;
	u32 lastKey;

	std::string searchQuery;
	bool isDeveloperMode;

	bool popupActive;
	int popupSelectedIndex;
	SettingItem *activePopupItem;
	int popupScrollOffset;

	bool scheduleRefresh = false;

	void refreshVisibleItems();
	void rebuildLayout();
	void ensureSelectionVisible();
	void openSearchKeyboard();
	void clearSearch();
};

} // namespace UI

#endif // SETTINGS_SCREEN_H
