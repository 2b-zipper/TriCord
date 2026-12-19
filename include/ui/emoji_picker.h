#ifndef EMOJI_PICKER_H
#define EMOJI_PICKER_H

#include "discord/types.h"
#include <citro2d.h>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace UI {

class EmojiPicker {
  public:
	enum class Mode { INPUT, REACTION };

	EmojiPicker();
	~EmojiPicker();

	void update(u32 kDown, u32 kHeld, u32 kUp, circlePosition circle);
	void render(C3D_RenderTarget *target, const Discord::Message *activeMsg);

	int getCurrentCategory() const { return currentCategoryIndex; }
	void reset();
	void setMode(Mode mode);
	Mode getMode() const { return mode; }
	bool isClosed() const { return closed; }
	bool isAnimating() const { return touchVelocityY != 0.0f || emojiScrollY != targetEmojiScrollY; }
	void setOnEmojiSelected(std::function<void(const std::string &)> callback) { onEmojiSelected = callback; }
	void setOnBackspace(std::function<void()> callback) { onBackspace = callback; }
	void setOnSend(std::function<void()> callback) { onSend = callback; }
	void setOnClosed(std::function<void()> callback) { onClosed = callback; }

	std::unordered_set<std::string> getVisibleTwemojisInChat(const std::vector<Discord::Message> &messages,
	                                                         float scrollY, float totalH);

  private:
	void handleCategoryChange(int delta);
	void ensureSelectionVisible();
	float footerHeight() const { return mode == Mode::INPUT ? INPUT_FOOTER_H : REACTION_FOOTER_H; }
	float visibleHeight() const { return 240.0f - HEADER_H - footerHeight(); }

	Mode mode = Mode::REACTION;
	int currentCategoryIndex = 0;
	int emojiIndex = 0;
	float emojiScrollY = 0.0f;
	float targetEmojiScrollY = 0.0f;
	int emojisPerRow = 11;
	bool closed = false;

	int keyRepeatTimer = 0;
	static const int REPEAT_INITIAL_DELAY = 25;
	static const int REPEAT_INTERVAL = 8;

	bool isDragging = false;
	float lastTouchX = 0.0f;
	float lastTouchY = 0.0f;
	float touchVelocityY = 0.0f;
	float touchStartX = 0.0f;
	float touchStartY = 0.0f;
	float dragDistance = 0.0f;
	int pendingTapIndex = -1;

	std::function<void(const std::string &)> onEmojiSelected;
	std::function<void()> onBackspace;
	std::function<void()> onSend;
	std::function<void()> onClosed;

	static const float CELL_SIZE;
	static const float EMOJI_SIZE;
	static const float HEADER_H;
	static const float INPUT_FOOTER_H;
	static const float REACTION_FOOTER_H;
};

} // namespace UI

#endif // EMOJI_PICKER_H
