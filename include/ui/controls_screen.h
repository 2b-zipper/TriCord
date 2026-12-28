#ifndef CONTROLS_SCREEN_H
#define CONTROLS_SCREEN_H

#include "ui/screen_manager.h"
#include <string>
#include <vector>

namespace UI {

class ControlsScreen : public Screen {
  public:
	ControlsScreen();
	virtual ~ControlsScreen() = default;

	void update() override;
	void renderTop(C3D_RenderTarget *target) override;
	void renderBottom(C3D_RenderTarget *target) override;
	void onEnter() override;

  private:
	struct Entry {
		const char *keyId;
		const char *descId;
	};

	struct Category {
		const char *titleId;
		std::vector<Entry> entries;
	};

	void selectCategory(int index);

	std::vector<Category> categories;
	int selectedCategory = 0;
	float scrollY = 0.0f;
	float maxScroll = 0.0f;
};

} // namespace UI

#endif // CONTROLS_SCREEN_H
