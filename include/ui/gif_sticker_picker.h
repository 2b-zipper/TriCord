#ifndef GIF_STICKER_PICKER_H
#define GIF_STICKER_PICKER_H

#include "discord/types.h"
#include <3ds.h>
#include <citro2d.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace UI {

// The composer's GIF and sticker panels (bottom screen). GIFs come from Discord's GIF search (Tenor):
// trending ones first, Y or the search bar for others. Stickers: the server's, then Discord's standard
// packs (the ones every account may send). Choosing one sends it right away (onGif / onSticker).
class GifStickerPicker {
  public:
	enum class Mode { GIF, STICKER };

	void open(Mode mode, const std::string &guildId);
	void update(u32 kDown, u32 kHeld);
	void render();
	// Top screen: the selected GIF / sticker big (it plays when it can), with its name: the preview before sending.
	void renderTop();
	bool isLoading() const;

	std::function<void(const Discord::Gif &)> onGif;
	std::function<void(const Discord::Sticker &)> onSticker;
	std::function<void()> onClose;
	std::function<void()> onSendDraft; // Y in the sticker panel: send the text being written

  private:
	struct State {
		std::mutex mutex;
		std::vector<Discord::Gif> gifs;
		std::vector<Discord::Sticker> stickers;
		bool loading = false;
		bool loaded = false;
		int generation = 0;
		std::string guildId; // whose stickers are in
	};

	void search(const std::string &query);
	void askQuery();
	int count();
	int columns() const;
	float cellW() const;
	float cellH() const;

	Mode mode = Mode::GIF;
	std::string guildId;
	std::string query;
	int selected = 0;
	int shownSelection = -1; // what render() last saw selected, and since when (a GIF plays after a short delay)
	u64 selectedSince = 0;
	float scroll = 0.0f;
	// GIFs and stickers load apart; `state` is the one of the current mode.
	std::shared_ptr<State> gifState = std::make_shared<State>();
	std::shared_ptr<State> stickerState = std::make_shared<State>();
	std::shared_ptr<State> state = gifState;
};

} // namespace UI

#endif // GIF_STICKER_PICKER_H
