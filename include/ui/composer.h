#ifndef COMPOSER_H
#define COMPOSER_H

#include "discord/types.h"
#include "ui/gif_sticker_picker.h"
#include <3ds.h>
#include <citro2d.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace UI {

class EmojiPicker;

// On-screen message composer drawn on the bottom screen (in the spirit of telegram-3ds), replacing the
// system keyboard applet for messages: AZERTY/QWERTY letters, two symbol pages with accents, the Twemoji
// picker, the server's custom emojis, Markdown formatting buttons, @mention suggestions, a cursor, and a
// live preview of the formatted message on the top screen. The system keyboard stays one button away.
class Composer {
  public:
	enum class Purpose { MESSAGE, REPLY, EDIT };

	struct Candidate {
		std::string display; // shown and inserted as "@display"
		std::string username;
		std::string userId;
	};

	Composer();
	~Composer();

	void open(Purpose purpose, const std::string &initial, const std::string &context, const std::string &guildId,
	          std::vector<Candidate> candidates);
	void close();
	bool isOpen() const { return opened; }
	bool isAnimating() const;
	Purpose purpose() const { return currentPurpose; }

	void update(u32 kDown, u32 kHeld, u32 kUp);
	// Formatted preview, drawn over the bottom of the chat on the top screen.
	void renderTopPreview();
	void renderBottom(C3D_RenderTarget *target);

	// Content ready for Discord (mentions and custom emojis turned into their <...> tokens).
	std::function<void(const std::string &content)> onSend;
	// Closed without sending; the raw draft is given back to be kept.
	std::function<void(const std::string &draft)> onCancel;
	// "Attach" pressed: the draft becomes the caption of the file.
	std::function<void(const std::string &draft)> onAttach;
	std::function<void()> onTyping;
	// A GIF (its tenor.com link) or a sticker was chosen: sent at once, the draft is kept (onCancel first).
	// The chosen GIF: its tenor.com link is what gets sent; the rest lets the chat show it at once.
	std::function<void(const Discord::Gif &gif)> onSendGif;
	std::function<void(const std::string &stickerId)> onSendSticker;
	// Twemoji the chat still shows, so that browsing the picker does not evict them.
	std::function<std::unordered_set<std::string>()> visibleEmojis;

  private:
	enum class Layout { LETTERS, SYMBOLS, SYMBOLS2, EMOJI, SERVER_EMOJI, GIF, STICKER };
	enum class Action { INSERT, SHIFT, BACKSPACE, TO_LETTERS, TO_SYMBOLS, TO_SYMBOLS2, EMOJI, SPACE, NEWLINE, SEND };

	struct Key {
		std::string label;
		std::string insert;
		Action action = Action::INSERT;
		float weight = 1.0f;
	};

	struct Line {
		size_t start = 0;
		size_t end = 0; // exclusive, without the '\n'
	};

	bool opened = false;
	Purpose currentPurpose = Purpose::MESSAGE;
	std::string contextLabel;
	std::string guildId;
	std::string text;
	size_t cursor = 0;
	Layout layout = Layout::LETTERS;
	bool shift = false;
	bool capsLock = false;
	u64 lastShiftTap = 0;
	bool azerty = false;

	// focus: row 0 = toolbar (or mention suggestions), rows 1.. = keys
	int focusRow = 1;
	int focusCol = 0;

	// key repeat (touch or buttons)
	int heldRow = -1, heldCol = -1;
	u64 heldSince = 0, lastRepeat = 0;
	u32 repeatKey = 0;

	std::vector<Line> lines;
	int firstLine = 0;
	bool layoutDirty = true;
	std::unordered_map<std::string, float> widthCache;

	std::vector<Candidate> candidates;
	std::vector<const Candidate *> suggestions;
	// "@Name" -> "<@id>", ":name:" -> "<:name:id>"
	std::vector<std::pair<std::string, std::string>> substitutions;

	std::unique_ptr<EmojiPicker> picker;
	int lastPickerCategory = -1;

	struct ServerEmojis {
		std::mutex mutex;
		std::vector<Discord::Emoji> emojis;
		bool loaded = false;
		bool loading = false;
		std::string guildId;
	};
	std::shared_ptr<ServerEmojis> serverEmojis = std::make_shared<ServerEmojis>();
	GifStickerPicker gifPicker;
	void openGifPicker(bool stickers);
	int serverIndex = 0;
	float serverScroll = 0.0f;

	u64 lastTypingSent = 0;

	std::vector<std::vector<Key>> rows() const;
	std::vector<std::string> toolbarLabels() const;

	void press(const Key &key);
	void pressToolbar(int index);
	void insertText(const std::string &s);
	void wrap(const std::string &marker);
	void backspace();
	void moveCursor(int delta);
	void moveCursorVertical(int delta);
	void setCursorFromTouch(int px, int py);
	void changed();
	void send();
	void openSystemKeyboard();
	void refreshSuggestions();
	void applySuggestion(const Candidate &c);
	std::string expanded(bool forPreview) const;

	size_t clusterEnd(size_t pos) const;
	size_t clusterStartBefore(size_t pos) const;
	float clusterWidth(const std::string &cluster);
	void relayout();
	int cursorLine() const;
	float lineWidthTo(const Line &line, size_t pos);

	void keyRect(const std::vector<std::vector<Key>> &r, int row, int col, float &x, float &y, float &w,
	             float &h) const;
	void toolbarRect(int index, float &x, float &y, float &w, float &h) const;
	bool hitTest(int px, int py, int &row, int &col) const;
	void moveFocus(int dRow, int dCol);
	void activateFocus();

	void updateServerEmojis(u32 kDown, u32 kHeld);
	void renderServerEmojis();
	void openServerEmojis();
};

} // namespace UI

#endif // COMPOSER_H
