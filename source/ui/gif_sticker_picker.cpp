#include "ui/gif_sticker_picker.h"
#include "core/i18n.h"
#include "discord/discord_client.h"
#include "ui/image_manager.h"
#include "ui/screen_manager.h"
#include "utils/gif_decoder.h"
#include "utils/redraw.h"
#include <algorithm>
#include <cmath>

namespace UI {

namespace {

constexpr float TOP = 26.0f;    // grid
constexpr float BOTTOM = 216.0f;
constexpr float LEFT = 4.0f;
constexpr float WIDTH = 312.0f;

constexpr int STICKER_FORMAT_APNG = 2;
constexpr int STICKER_FORMAT_LOTTIE = 3;
constexpr int STICKER_FORMAT_GIF = 4;

// Same addresses (and sizes) as the chat's stickers: what the picker loaded is already there in the chat.
std::string stickerUrl(const Discord::Sticker &s) {
	const char *ext = s.format_type == STICKER_FORMAT_LOTTIE ? ".json" : s.format_type == STICKER_FORMAT_GIF ? ".gif"
	                                                                                                           : ".png";
	return "https://cdn.discordapp.com/stickers/" + s.id + ext;
}

// Cuts text so it fits in maxW, without splitting a UTF-8 sequence (as media_overlay.cpp).
std::string fitText(const std::string &text, float scale, float maxW) {
	if (measureText(text, scale, scale) <= maxW) {
		return text;
	}
	std::string s = text;
	while (!s.empty() && measureText(s + "...", scale, scale) > maxW) {
		s.pop_back();
		while (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0x80) {
			s.pop_back();
		}
		if (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0xC0) {
			s.pop_back();
		}
	}
	return s + "...";
}

int stickerDim(const Discord::Sticker &s) {
	return (s.format_type == STICKER_FORMAT_APNG || s.format_type == STICKER_FORMAT_LOTTIE) ? 100 : 160;
}

// How long a GIF stays selected before it is downloaded to play: moving across the grid must not start a
// download (a few hundred KB each) for every cell passed.
constexpr u64 PLAY_DELAY_MS = 350;

// True when the picture was drawn. An animation only advances when `animate` (markDrawn); otherwise it stays
// on its first frame.
bool drawThumb(const std::string &url, int w, int h, float x, float y, float cw, float ch, bool animate = true,
               float z = 0.56f) {
	auto &images = ImageManager::getInstance();
	const ImageManager::ImageInfo info = images.getImageInfo(url);
	if (info.tex && info.originalW > 0 && info.originalH > 0) {
		Tex3DS_SubTexture sub = {(u16)info.originalW, (u16)info.originalH, 0.0f, 1.0f,
		                         (float)info.originalW / info.tex->width,
		                         1.0f - (float)info.originalH / info.tex->height};
		const float k = std::min(cw / info.originalW, ch / info.originalH);
		const float dw = info.originalW * k, dh = info.originalH * k;
		C2D_DrawImageAt({info.tex, &sub}, x + (cw - dw) / 2.0f, y + (ch - dh) / 2.0f, z, nullptr, k, k);
		if (animate) {
			images.markDrawn(info.animation);
		}
		return true;
	} else if (!info.failed && !url.empty()) {
		images.prefetch(url, w, h, Network::RequestPriority::INTERACTIVE);
	}
	return false;
}

// Whether the selected GIF is downloaded whole to play. A big GIF stays on its first frame: its start (the
// thumbnail) already told its size, which is why a GIF whose start is not loaded yet waits.
bool canPlay(const Discord::Gif &g) {
	if (g.animated.empty()) {
		return false;
	}
	auto &images = ImageManager::getInstance();
	if (images.getImageInfo(g.animated).failed) {
		return false;
	}
	const size_t size = images.knownSize(g.animated);
	if (size == 0 && Utils::Gif::isStillUrl(g.preview)) {
		return false;
	}
	return Utils::Gif::worthPlaying(size);
}

} // namespace

void GifStickerPicker::open(Mode m, const std::string &guild) {
	mode = m;
	state = mode == Mode::GIF ? gifState : stickerState;
	selected = 0;
	scroll = 0.0f;
	shownSelection = -1;
	if (mode == Mode::GIF) {
		std::lock_guard<std::mutex> lock(state->mutex);
		if (!state->gifs.empty() || state->loading) {
			return; // the last results stay (trending or the last search)
		}
	} else {
		std::lock_guard<std::mutex> lock(state->mutex);
		if (state->guildId == guild && (!state->stickers.empty() || state->loading)) {
			return;
		}
	}
	guildId = guild;
	if (mode == Mode::GIF) {
		search(query);
		return;
	}
	auto st = state;
	int gen;
	{
		std::lock_guard<std::mutex> lock(st->mutex);
		st->loading = true;
		st->loaded = false;
		st->stickers.clear();
		st->guildId = guild;
		gen = ++st->generation;
	}
	Discord::DiscordClient::getInstance().fetchStickers(guild, [st, gen](const std::vector<Discord::Sticker> &list) {
		std::lock_guard<std::mutex> lock(st->mutex);
		if (gen != st->generation) {
			return;
		}
		st->stickers = list;
		st->loading = false;
		st->loaded = true;
		Utils::requestRedraw();
	});
}

void GifStickerPicker::search(const std::string &q) {
	query = q;
	selected = 0;
	scroll = 0.0f;
	auto st = state;
	int gen;
	{
		std::lock_guard<std::mutex> lock(st->mutex);
		st->loading = true;
		st->loaded = false;
		st->gifs.clear();
		gen = ++st->generation;
	}
	Discord::DiscordClient::getInstance().fetchGifs(q, [st, gen](const std::vector<Discord::Gif> &list) {
		std::lock_guard<std::mutex> lock(st->mutex);
		if (gen != st->generation) {
			return;
		}
		st->gifs = list;
		st->loading = false;
		st->loaded = true;
		Utils::requestRedraw();
	});
}

void GifStickerPicker::askQuery() {
	SwkbdState swkbd;
	char buf[128] = {0};
	swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, 100);
	swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT | SWKBD_DARKEN_TOP_SCREEN | SWKBD_ALLOW_HOME |
	                             SWKBD_ALLOW_RESET | SWKBD_ALLOW_POWER);
	swkbdSetInitialText(&swkbd, query.c_str());
	swkbdSetHintText(&swkbd, TR("picker.search_gifs").c_str());
	swkbdSetButton(&swkbd, SWKBD_BUTTON_LEFT, TR("common.cancel").c_str(), false);
	swkbdSetButton(&swkbd, SWKBD_BUTTON_RIGHT, TR("picker.search").c_str(), true);
	if (swkbdInputText(&swkbd, buf, sizeof(buf)) == SWKBD_BUTTON_RIGHT) {
		std::string q = buf;
		const size_t a = q.find_first_not_of(' ');
		q = a == std::string::npos ? "" : q.substr(a, q.find_last_not_of(' ') - a + 1);
		search(q);
	}
	Utils::requestRedraw();
}

bool GifStickerPicker::isLoading() const {
	std::lock_guard<std::mutex> lock(state->mutex);
	return state->loading;
}

int GifStickerPicker::count() {
	std::lock_guard<std::mutex> lock(state->mutex);
	return mode == Mode::GIF ? (int)state->gifs.size() : (int)state->stickers.size();
}

int GifStickerPicker::columns() const { return mode == Mode::GIF ? 3 : 4; }
float GifStickerPicker::cellW() const { return WIDTH / columns(); }
float GifStickerPicker::cellH() const { return mode == Mode::GIF ? 70.0f : 78.0f; }

void GifStickerPicker::update(u32 kDown, u32 kHeld) {
	if (kDown) {
		Utils::requestRedraw();
	}
	if (kDown & (KEY_B | KEY_X | KEY_SELECT)) {
		if (onClose) {
			onClose();
		}
		return;
	}
	if (kDown & KEY_Y) {
		if (mode == Mode::GIF) {
			askQuery();
		} else if (onSendDraft) {
			onSendDraft();
		}
		return;
	}
	const int n = count();
	const int cols = columns();
	int chosen = -1;
	if (n > 0) {
		if (kDown & KEY_RIGHT) {
			selected = std::min(n - 1, selected + 1);
		}
		if (kDown & KEY_LEFT) {
			selected = std::max(0, selected - 1);
		}
		if (kDown & KEY_DOWN) {
			selected = std::min(n - 1, selected + cols);
		}
		if (kDown & KEY_UP) {
			selected = std::max(0, selected - cols);
		}
		const int page = cols * (int)((BOTTOM - TOP) / cellH());
		if (kDown & KEY_R) {
			selected = std::min(n - 1, selected + page);
		}
		if (kDown & KEY_L) {
			selected = std::max(0, selected - page);
		}
		if (kDown & KEY_A) {
			chosen = selected;
		}
	}
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		if (t.py < TOP) {
			if (mode == Mode::GIF && t.px < 250) {
				askQuery();
				return;
			}
			if (t.px >= 280 && onClose) { // the (x)
				onClose();
				return;
			}
		} else if (t.py < BOTTOM && n > 0) {
			const int col = (int)((t.px - LEFT) / cellW());
			const int row = (int)((t.py - TOP + scroll) / cellH());
			const int idx = row * cols + col;
			if (col >= 0 && col < cols && idx >= 0 && idx < n) {
				// first tap selects (the name shows below), a second one sends
				if (idx == selected) {
					chosen = idx;
				}
				selected = idx;
			}
		}
	}
	circlePosition circle;
	hidCircleRead(&circle);
	if (std::abs(circle.dy) > 40 && n > 0) {
		scroll -= circle.dy * 0.06f;
	}
	(void)kHeld;

	// keep the selection on screen
	const float visible = BOTTOM - TOP;
	const float rowTop = (selected / cols) * cellH();
	if (kDown & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT | KEY_L | KEY_R)) {
		if (rowTop < scroll) {
			scroll = rowTop;
		} else if (rowTop + cellH() > scroll + visible) {
			scroll = rowTop + cellH() - visible;
		}
	}
	const float total = ((n + cols - 1) / cols) * cellH();
	scroll = std::max(0.0f, std::min(scroll, std::max(0.0f, total - visible)));

	if (chosen >= 0) {
		std::unique_lock<std::mutex> lock(state->mutex);
		if (mode == Mode::GIF && chosen < (int)state->gifs.size()) {
			const Discord::Gif gif = state->gifs[chosen];
			lock.unlock();
			if (onGif) {
				onGif(gif);
			}
		} else if (mode == Mode::STICKER && chosen < (int)state->stickers.size()) {
			const Discord::Sticker sticker = state->stickers[chosen];
			lock.unlock();
			if (onSticker) {
				onSticker(sticker);
			}
		}
	}
}

void GifStickerPicker::renderTop() {
	Discord::Gif gif;
	Discord::Sticker sticker;
	bool have = false;
	bool loading = false;
	{
		std::lock_guard<std::mutex> lock(state->mutex);
		loading = state->loading;
		if (mode == Mode::GIF && selected >= 0 && selected < (int)state->gifs.size()) {
			gif = state->gifs[selected];
			have = true;
		} else if (mode == Mode::STICKER && selected >= 0 && selected < (int)state->stickers.size()) {
			sticker = state->stickers[selected];
			have = true;
		}
	}
	constexpr float PANEL_H = 176.0f;
	const float y0 = 240.0f - PANEL_H;
	C2D_DrawRectSolid(0, y0, 0.9f, 400, PANEL_H, ScreenManager::colorBackgroundDark());
	C2D_DrawRectSolid(0, y0, 0.91f, 400, 2, ScreenManager::colorAccent());
	const float boxX = 8.0f, boxY = y0 + 8.0f, boxW = 384.0f, boxH = PANEL_H - 36.0f;
	if (!have) {
		drawCenteredText(y0 + PANEL_H / 2 - 8, 0.93f, 0.5f, 0.5f, ScreenManager::colorTextMuted(),
		                 TR(loading ? "common.loading" : "picker.nothing"), 400.0f);
		return;
	}

	std::string name;
	bool shown = false;
	std::string note;
	if (mode == Mode::GIF) {
		name = gif.title;
		const bool dwelled = selected == shownSelection && osGetTime() - selectedSince >= PLAY_DELAY_MS;
		if (dwelled && canPlay(gif)) {
			shown = drawThumb(gif.animated, gif.width, gif.height, boxX, boxY, boxW, boxH, true, 0.93f);
		}
		if (!shown && !gif.preview.empty()) {
			shown = drawThumb(gif.preview, gif.width, gif.height, boxX, boxY, boxW, boxH, false, 0.93f);
		}
		auto &images = ImageManager::getInstance();
		const size_t size = images.knownSize(gif.animated);
		if (size != 0 && !Utils::Gif::worthPlaying(size)) {
			note = TR("picker.too_big");
		}
	} else {
		name = sticker.name;
		shown = drawThumb(stickerUrl(sticker), stickerDim(sticker), stickerDim(sticker), boxX, boxY, boxW, boxH, true,
		                  0.93f);
	}
	if (!shown) {
		// Still on its way: "loading"; no picture the console can read (or it failed): the name only, as below.
		const bool nothing = mode == Mode::GIF && (gif.preview.empty() || ImageManager::getInstance().getImageInfo(gif.preview).failed);
		if (!nothing) {
			drawCenteredText(boxY + boxH / 2 - 8, 0.93f, 0.5f, 0.5f, ScreenManager::colorTextMuted(),
			                 TR("common.loading"), 400.0f);
		}
	}
	if (!note.empty()) {
		drawText(8.0f, 240.0f - 28.0f, 0.95f, 0.34f, 0.34f, ScreenManager::colorTextMuted(), fitText(note, 0.34f, 384.0f));
	}
	drawText(8.0f, 240.0f - 16.0f, 0.95f, 0.4f, 0.4f, ScreenManager::colorText(), fitText(name, 0.4f, 384.0f));
}

void GifStickerPicker::render() {
	C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, ScreenManager::colorBackgroundDark());
	std::vector<Discord::Gif> gifs;
	std::vector<Discord::Sticker> stickers;
	bool loading, loaded;
	{
		std::lock_guard<std::mutex> lock(state->mutex);
		if (mode == Mode::GIF) {
			gifs = state->gifs;
		} else {
			stickers = state->stickers;
		}
		loading = state->loading;
		loaded = state->loaded;
	}
	const int n = mode == Mode::GIF ? (int)gifs.size() : (int)stickers.size();
	const int cols = columns();
	const float cw = cellW(), ch = cellH();

	// The selected GIF plays once it has stayed selected a moment (see PLAY_DELAY_MS).
	if (selected != shownSelection) {
		shownSelection = selected;
		selectedSince = osGetTime();
	}
	const bool dwelled = osGetTime() - selectedSince >= PLAY_DELAY_MS;
	if (!dwelled) {
		Utils::requestRedraw(); // come back when the delay is over
	}
	auto &images = ImageManager::getInstance();

	for (int i = 0; i < n; i++) {
		const float x = LEFT + (i % cols) * cw;
		const float y = TOP + (i / cols) * ch - scroll;
		if (y + ch < TOP || y > BOTTOM) {
			continue;
		}
		drawRoundedRect(x + 2, y + 2, 0.52f, cw - 4, ch - 4, 6.0f, ScreenManager::colorBackgroundLight());
		if (mode == Mode::GIF) {
			const Discord::Gif &g = gifs[i];
			// The selected one plays (its still stays until the GIF is loaded); the others are stills, so a
			// page of GIFs never holds a dozen animations in memory.
			const int tw = g.width > 0 ? std::min(g.width, 200) : 160;
			const int th = g.height > 0 ? std::min(g.height, 200) : 120;
			bool shown = false;
			if (i == selected && dwelled && canPlay(g)) {
				shown = drawThumb(g.animated, tw, th, x + 4, y + 4, cw - 8, ch - 8, true);
			}
			if (!shown && !g.preview.empty()) {
				// The still: the start of a big GIF (its real size sets how much of it is fetched), or a small
				// picture. Never animated: only the selected GIF plays.
				shown = drawThumb(g.preview, g.width, g.height, x + 4, y + 4, cw - 8, ch - 8, false);
			}
			if (!shown && (g.preview.empty() || images.getImageInfo(g.preview).failed)) {
				// Nothing to show (no picture the console reads, or it failed): the GIF's name.
				drawText(x + 8, y + 8, 0.6f, 0.36f, 0.36f, ScreenManager::colorTextMuted(), fitText(g.title, 0.36f, cw - 16));
			}
		} else {
			const Discord::Sticker &s = stickers[i];
			const int dim = stickerDim(s);
			drawThumb(stickerUrl(s), dim, dim, x + 5, y + 5, cw - 10, ch - 10);
		}
		if (i == selected) {
			drawRoundedRect(x + 1, y + 1, 0.57f, cw - 2, 3, 1.5f, ScreenManager::colorSelection());
			drawRoundedRect(x + 1, y + ch - 4, 0.57f, cw - 2, 3, 1.5f, ScreenManager::colorSelection());
			drawRoundedRect(x + 1, y + 1, 0.57f, 3, ch - 2, 1.5f, ScreenManager::colorSelection());
			drawRoundedRect(x + cw - 4, y + 1, 0.57f, 3, ch - 2, 1.5f, ScreenManager::colorSelection());
		}
	}
	if (loading) {
		drawCenteredText(110.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), TR("common.loading"), 320.0f);
	} else if (loaded && n == 0) {
		drawCenteredText(110.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), TR("picker.nothing"), 320.0f);
	}

	// header: title and, for GIFs, the search bar
	C2D_DrawRectSolid(0, 0, 0.65f, 320, TOP - 2, ScreenManager::colorBackgroundDark());
	if (mode == Mode::GIF) {
		drawRoundedRect(4, 3, 0.66f, 246, 19, 9.0f, ScreenManager::colorBackgroundLight());
		const std::string shown = query.empty() ? TR("picker.search_gifs") : query;
		drawText(14.0f, 6.0f, 0.67f, 0.42f, 0.42f,
		         query.empty() ? ScreenManager::colorTextMuted() : ScreenManager::colorText(),
		         fitText(shown, 0.42f, 228.0f));
		drawText(256.0f, 6.0f, 0.67f, 0.42f, 0.42f, ScreenManager::colorText(), "GIF");
	} else {
		drawText(8.0f, 6.0f, 0.67f, 0.45f, 0.45f, ScreenManager::colorText(), TR("picker.stickers"));
	}
	drawText(296.0f, 4.0f, 0.67f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), "x");

	// footer: what is selected, and the buttons
	C2D_DrawRectSolid(0, BOTTOM, 0.7f, 320, 240 - BOTTOM, ScreenManager::colorBackgroundDark());
	std::string name;
	if (selected >= 0 && selected < n) {
		if (mode == Mode::GIF) {
			name = gifs[selected].title;
		} else {
			name = stickers[selected].name;
			if (!stickers[selected].packName.empty()) {
				name += " (" + stickers[selected].packName + ")";
			}
		}
	}
	const std::string hints = "\uE000 " + TR("common.send") + "   \uE001 " + TR("common.back") +
	                          (mode == Mode::GIF ? "   \uE003 " + TR("picker.search") : std::string());
	if (!name.empty()) {
		drawText(6.0f, BOTTOM + 1, 0.75f, 0.38f, 0.38f, ScreenManager::colorText(), fitText(name, 0.38f, 308.0f));
	}
	drawText(6.0f, BOTTOM + 12, 0.75f, 0.36f, 0.36f, ScreenManager::colorTextMuted(), hints);
}

} // namespace UI
