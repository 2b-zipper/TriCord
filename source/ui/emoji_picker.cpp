#include "ui/emoji_picker.h"
#include "core/i18n.h"
#include "ui/emoji_manager.h"
#include "ui/image_manager.h"
#include "ui/screen_manager.h"
#include "utils/utf8_utils.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

namespace UI {

namespace {

// romfs:/emoji_names.txt (tools/make_emoji_names.pl): "<hex without fe0f>\t<words>", English shortcodes and
// names (gemoji) and French ones (CLDR). Loaded at the first search, one entry per emoji of the picker.
std::vector<std::string> s_words;
bool s_wordsLoaded = false;

std::string withoutFe0f(const std::string &hex) {
	std::string out;
	size_t start = 0;
	while (start <= hex.size()) {
		size_t end = hex.find('-', start);
		if (end == std::string::npos) {
			end = hex.size();
		}
		const std::string part = hex.substr(start, end - start);
		if (!part.empty() && part != "fe0f") {
			out += (out.empty() ? "" : "-") + part;
		}
		start = end + 1;
	}
	return out;
}

void loadWords(const std::vector<std::string> &codepoints) {
	if (s_wordsLoaded) {
		return;
	}
	s_wordsLoaded = true;
	std::unordered_map<std::string, size_t> index;
	for (size_t i = 0; i < codepoints.size(); i++) {
		index.emplace(withoutFe0f(codepoints[i]), i);
	}
	s_words.assign(codepoints.size(), std::string());
	std::ifstream f("romfs:/emoji_names.txt");
	std::string line;
	while (std::getline(f, line)) {
		const size_t tab = line.find('\t');
		if (tab == std::string::npos) {
			continue;
		}
		auto it = index.find(line.substr(0, tab));
		if (it != index.end()) {
			s_words[it->second] = " " + line.substr(tab + 1); // " word word": a word starts after a space
		}
	}
}

// Lower case without accents (what the names file holds), ":" and "_" as spaces.
std::string foldQuery(const std::string &in) {
	static const std::pair<const char *, char> ACCENTS[] = {
	    {"\xC3\xA0", 'a'}, {"\xC3\xA2", 'a'}, {"\xC3\xA4", 'a'}, {"\xC3\xA9", 'e'}, {"\xC3\xA8", 'e'},
	    {"\xC3\xAA", 'e'}, {"\xC3\xAB", 'e'}, {"\xC3\xAE", 'i'}, {"\xC3\xAF", 'i'}, {"\xC3\xB4", 'o'},
	    {"\xC3\xB6", 'o'}, {"\xC3\xB9", 'u'}, {"\xC3\xBB", 'u'}, {"\xC3\xBC", 'u'}, {"\xC3\xA7", 'c'},
	    {"\xC3\x80", 'a'}, {"\xC3\x89", 'e'}, {"\xC3\x88", 'e'}, {"\xC3\x87", 'c'}, {"\xC3\xB1", 'n'}};
	std::string out;
	for (size_t i = 0; i < in.size();) {
		bool done = false;
		for (const auto &a : ACCENTS) {
			if (in.compare(i, 2, a.first) == 0) {
				out += a.second;
				i += 2;
				done = true;
				break;
			}
		}
		if (done) {
			continue;
		}
		const unsigned char c = (unsigned char)in[i++];
		out += (c == ':' || c == '_') ? ' ' : (char)tolower(c);
	}
	return out;
}

} // namespace

const float EmojiPicker::CELL_SIZE = 28.0f;
const float EmojiPicker::EMOJI_SIZE = 22.0f;
const float EmojiPicker::HEADER_H = 35.0f;

EmojiPicker::EmojiPicker() { reset(); }
EmojiPicker::~EmojiPicker() {}

void EmojiPicker::reset() {
	currentCategoryIndex = 0;
	emojiIndex = 0;
	emojiScrollY = 0.0f;
	targetEmojiScrollY = 0.0f;
	closed = false;
	isDragging = false;
	touchVelocityY = 0.0f;
	pendingTapIndex = -1;
	keyRepeatTimer = 0;
}

const std::vector<size_t> &EmojiPicker::currentList() const {
	static const std::vector<size_t> EMPTY;
	if (searching()) {
		return results;
	}
	const auto &categories = EmojiManager::getInstance().getCategories();
	return currentCategoryIndex < (int)categories.size() ? categories[currentCategoryIndex].emojiIndices : EMPTY;
}

void EmojiPicker::runSearch(const std::string &text) {
	query = text;
	results.clear();
	emojiIndex = 0;
	targetEmojiScrollY = emojiScrollY = 0.0f;
	const auto &codepoints = EmojiManager::getInstance().getCodepoints();
	loadWords(codepoints);
	std::vector<std::string> terms;
	const std::string folded = foldQuery(text);
	for (size_t i = 0; i < folded.size();) {
		const size_t end = std::min(folded.find(' ', i), folded.size());
		if (end > i) {
			terms.push_back(" " + folded.substr(i, end - i)); // a word that starts with it
		}
		i = end + 1;
	}
	if (terms.empty()) {
		return;
	}
	// In the order of the categories, as the picker shows them.
	for (const auto &cat : EmojiManager::getInstance().getCategories()) {
		for (size_t idx : cat.emojiIndices) {
			if (idx >= s_words.size() || s_words[idx].empty()) {
				continue;
			}
			const std::string &w = s_words[idx];
			if (std::all_of(terms.begin(), terms.end(), [&](const std::string &t) { return w.find(t) != std::string::npos; })) {
				results.push_back(idx);
			}
		}
	}
}

void EmojiPicker::askSearch() {
	SwkbdState swkbd;
	char buf[96] = {0};
	swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, 60);
	swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT | SWKBD_DARKEN_TOP_SCREEN | SWKBD_ALLOW_HOME |
	                             SWKBD_ALLOW_RESET | SWKBD_ALLOW_POWER);
	swkbdSetInitialText(&swkbd, query.c_str());
	swkbdSetHintText(&swkbd, TR("picker.search_emoji").c_str());
	swkbdSetButton(&swkbd, SWKBD_BUTTON_LEFT, TR("common.cancel").c_str(), false);
	swkbdSetButton(&swkbd, SWKBD_BUTTON_RIGHT, TR("picker.search").c_str(), true);
	if (swkbdInputText(&swkbd, buf, sizeof(buf)) == SWKBD_BUTTON_RIGHT) {
		runSearch(buf);
	}
}

void EmojiPicker::handleCategoryChange(int delta) {
	auto &emojiMgr = EmojiManager::getInstance();
	const auto &categories = emojiMgr.getCategories();
	if (categories.empty()) {
		return;
	}
	const int tabs = SEARCH_TAB + 1;
	currentCategoryIndex = (currentCategoryIndex + tabs + delta) % tabs;
	emojiIndex = 0;
	targetEmojiScrollY = 0.0f;
	emojiScrollY = 0.0f;
	if (searching() && query.empty()) {
		askSearch();
	}
}

void EmojiPicker::update(u32 kDown, u32 kHeld, u32 kUp, circlePosition circle) {
	auto &emojiMgr = EmojiManager::getInstance();
	const auto &categories = emojiMgr.getCategories();
	if (categories.empty()) {
		return;
	}

	const std::vector<size_t> &list = currentList();
	const float VISIBLE_H = 240.0f - HEADER_H;
	int rowsCount = (list.size() + emojisPerRow - 1) / emojisPerRow;
	float totalH = rowsCount * CELL_SIZE;

	touchPosition touch;
	hidTouchRead(&touch);

	if (kDown & KEY_TOUCH) {
		if (touch.py < HEADER_H) {
			int catIdx = touch.px / (320.0f / (SEARCH_TAB + 1));
			if (catIdx == SEARCH_TAB) {
				// the magnifier: (again) a search
				currentCategoryIndex = SEARCH_TAB;
				pendingTapIndex = -1;
				askSearch();
			} else if (catIdx >= 0 && catIdx < SEARCH_TAB && catIdx != currentCategoryIndex) {
				currentCategoryIndex = catIdx;
				emojiIndex = 0;
				targetEmojiScrollY = 0.0f;
				emojiScrollY = 0.0f;
				pendingTapIndex = -1;
			}
		} else {
			isDragging = true;
			lastTouchY = touch.py;
			touchStartX = touch.px;
			touchStartY = touch.py;
			touchVelocityY = 0.0f;
		}
	} else if (kHeld & KEY_TOUCH) {
		if (isDragging) {
			float deltaY = touch.py - lastTouchY;
			targetEmojiScrollY -= deltaY;
			touchVelocityY = deltaY;
			lastTouchY = touch.py;
		}
	} else if (kUp & KEY_TOUCH) {
		if (isDragging) {
			isDragging = false;
			float totalDrag = std::abs(touchStartY - lastTouchY);
			if (totalDrag < 30.0f) {
				touchVelocityY = 0.0f;
				float gridW = emojisPerRow * CELL_SIZE;
				float xOffset = (320.0f - gridW) / 2.0f;
				int col = (int)((touchStartX - xOffset) / CELL_SIZE);
				int row = (int)((touchStartY - HEADER_H + emojiScrollY) / CELL_SIZE);
				if (col >= 0 && col < emojisPerRow && row >= 0) {
					int idx = row * emojisPerRow + col;
					if (idx >= 0 && idx < (int)list.size()) {
						if (idx == pendingTapIndex) {
							if (onEmojiSelected) {
								const auto &allCodepoints = emojiMgr.getCodepoints();
								onEmojiSelected(Utils::Utf8::hexToUtf8(allCodepoints[list[idx]]));
							}
							pendingTapIndex = -1;
						} else {
							emojiIndex = idx;
							pendingTapIndex = idx;
						}
					}
				}
			}
		}
	}

	if (!isDragging) {
		targetEmojiScrollY -= touchVelocityY;
		touchVelocityY *= 0.85f;
		if (std::fabs(touchVelocityY) < 0.1f) {
			touchVelocityY = 0.0f;
		}
	}

	if (abs(circle.dy) > 35) {
		targetEmojiScrollY -= circle.dy * 0.08f;
	}

	if (kDown & KEY_R) {
		handleCategoryChange(1);
	} else if (kDown & KEY_L) {
		handleCategoryChange(-1);
	}

	if (kDown & KEY_B) {
		closed = true;
		if (onClosed) {
			onClosed();
		}
		return;
	}

	bool up = false, down = false, left = false, right = false;
	if (kDown & KEY_UP) {
		up = true;
		keyRepeatTimer = 0;
	}
	if (kDown & KEY_DOWN) {
		down = true;
		keyRepeatTimer = 0;
	}
	if (kDown & KEY_LEFT) {
		left = true;
		keyRepeatTimer = 0;
	}
	if (kDown & KEY_RIGHT) {
		right = true;
		keyRepeatTimer = 0;
	}

	if (kHeld & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT)) {
		keyRepeatTimer++;
		if (keyRepeatTimer >= REPEAT_INITIAL_DELAY && (keyRepeatTimer - REPEAT_INITIAL_DELAY) % REPEAT_INTERVAL == 0) {
			if (kHeld & KEY_UP) {
				up = true;
			}
			if (kHeld & KEY_DOWN) {
				down = true;
			}
			if (kHeld & KEY_LEFT) {
				left = true;
			}
			if (kHeld & KEY_RIGHT) {
				right = true;
			}
		}
	} else {
		keyRepeatTimer = 0;
	}

	if (up || down || left || right) {
		int firstVisibleRow = (int)(targetEmojiScrollY / CELL_SIZE);
		int lastVisibleRow = (int)((targetEmojiScrollY + VISIBLE_H - 1) / CELL_SIZE);
		int selRow = emojiIndex / emojisPerRow;
		int selCol = emojiIndex % emojisPerRow;

		if (selRow < firstVisibleRow || selRow > lastVisibleRow) {
			int snapRow = (selRow < firstVisibleRow) ? firstVisibleRow : lastVisibleRow;
			emojiIndex = snapRow * emojisPerRow + selCol;
		} else {
			if (up) {
				emojiIndex -= emojisPerRow;
			}
			if (down) {
				emojiIndex += emojisPerRow;
			}
			if (left) {
				emojiIndex--;
			}
			if (right) {
				emojiIndex++;
			}
			ensureSelectionVisible();
		}

		if (emojiIndex < 0) {
			emojiIndex = 0;
		}
		if (emojiIndex >= (int)list.size()) {
			emojiIndex = (int)list.size() - 1;
		}
	}

	if ((kDown & KEY_A) && onEmojiSelected && emojiIndex >= 0 && emojiIndex < (int)list.size()) {
		const auto &allCodepoints = emojiMgr.getCodepoints();
		onEmojiSelected(Utils::Utf8::hexToUtf8(allCodepoints[list[emojiIndex]]));
	}

	if (targetEmojiScrollY < 0) {
		targetEmojiScrollY = 0;
		touchVelocityY = 0.0f;
	}
	if (totalH > VISIBLE_H && targetEmojiScrollY > totalH - VISIBLE_H) {
		targetEmojiScrollY = totalH - VISIBLE_H;
		touchVelocityY = 0.0f;
	}

	emojiScrollY += (targetEmojiScrollY - emojiScrollY) * 0.25f;
	if (std::fabs(targetEmojiScrollY - emojiScrollY) < 0.5f) {
		emojiScrollY = targetEmojiScrollY;
	}
}

void EmojiPicker::ensureSelectionVisible() {
	int row = emojiIndex / emojisPerRow;
	const float VISIBLE_H = 240.0f - HEADER_H;
	float yStart = row * CELL_SIZE;
	float yEnd = yStart + CELL_SIZE;

	if (yStart < targetEmojiScrollY) {
		targetEmojiScrollY = yStart;
	} else if (yEnd > targetEmojiScrollY + VISIBLE_H) {
		targetEmojiScrollY = yEnd - VISIBLE_H;
	}
}

void EmojiPicker::render(C3D_RenderTarget *target, const Discord::Message *activeMsg) {
	auto &emojiMgr = EmojiManager::getInstance();
	const auto &categories = emojiMgr.getCategories();
	const auto &allCodepoints = emojiMgr.getCodepoints();

	if (categories.empty()) {
		return;
	}

	drawRoundedRect(0, 0, 0.45f, 320, HEADER_H, 0.0f, ScreenManager::colorBackgroundLight());

	const float tabW = 320.0f / (SEARCH_TAB + 1);
	const char *tabIcons[] = {
	    "romfs:/discord-icons/reaction.png", "romfs:/discord-icons/nature.png",
	    "romfs:/discord-icons/food.png",     "romfs:/discord-icons/gamecontroller.png",
	    "romfs:/discord-icons/bicycle.png",  "romfs:/discord-icons/object.png",
	    "romfs:/discord-icons/heart.png",    "romfs:/discord-icons/flag.png",
	};

	for (int i = 0; i < 8; i++) {
		C3D_Tex *tex = UI::ImageManager::getInstance().getLocalImage(tabIcons[i]);
		if (tex) {
			float iconSize = 16.0f;
			Tex3DS_SubTexture subtex = {(u16)tex->width, (u16)tex->height, 0.0f, 1.0f, 1.0f, 0.0f};
			C2D_Image img = {tex, &subtex};
			C2D_ImageTint tint;
			C2D_PlainImageTint(
			    &tint, (i == currentCategoryIndex) ? ScreenManager::colorWhite() : ScreenManager::colorText(), 1.0f);
			C2D_DrawImageAt(img, i * tabW + (tabW - iconSize) / 2.0f, 9.0f, 0.47f, &tint, iconSize / tex->width,
			                iconSize / tex->height);
		}
		if (i == currentCategoryIndex) {
			drawRoundedRect(i * tabW, HEADER_H - 2, 0.47f, tabW, 2, 0.0f, ScreenManager::colorSelection());
		}
	}
	{
		// the search tab: a magnifier
		const u32 ink = searching() ? ScreenManager::colorWhite() : ScreenManager::colorText();
		const float cx = SEARCH_TAB * tabW + tabW / 2.0f - 2.0f, cy = 15.0f;
		C2D_DrawCircleSolid(cx, cy, 0.47f, 6.0f, ink);
		C2D_DrawCircleSolid(cx, cy, 0.471f, 4.2f, ScreenManager::colorBackgroundLight());
		C2D_DrawLine(cx + 4.0f, cy + 4.0f, ink, cx + 8.5f, cy + 8.5f, ink, 2.2f, 0.472f);
		if (searching()) {
			drawRoundedRect(SEARCH_TAB * tabW, HEADER_H - 2, 0.47f, tabW, 2, 0.0f, ScreenManager::colorSelection());
		}
	}

	const std::vector<size_t> &list = currentList();
	const float VISIBLE_H = 240.0f - HEADER_H;
	if (searching() && list.empty()) {
		drawCenteredText(110.0f, 0.45f, 0.45f, 0.45f, ScreenManager::colorTextMuted(),
		                 query.empty() ? TR("picker.search_emoji") : TR("picker.nothing") + " : " + query, 320.0f);
	}
	float gridW = emojisPerRow * CELL_SIZE;
	float xOffset = (320.0f - gridW) / 2.0f;

	int minRow = std::max(0, (int)(emojiScrollY / CELL_SIZE) - 1);
	int maxRow = (int)((emojiScrollY + VISIBLE_H) / CELL_SIZE) + 2;
	size_t startIndex = (size_t)minRow * emojisPerRow;
	size_t endIndex = std::min(list.size(), (size_t)maxRow * emojisPerRow);

	std::unordered_set<std::string> activeMsgReactedHexes;
	if (activeMsg) {
		for (const auto &r : activeMsg->reactions) {
			if (r.me) {
				if (r.emoji.hex.empty()) {
					const_cast<Discord::Emoji &>(r.emoji).hex = Utils::Utf8::utf8ToHex(r.emoji.name);
				}
				activeMsgReactedHexes.insert(r.emoji.hex);
			}
		}
	}

	for (size_t i = startIndex; i < endIndex; i++) {
		size_t globalIdx = list[i];
		size_t row = i / (size_t)emojisPerRow;
		size_t col = i % (size_t)emojisPerRow;
		float x = xOffset + (float)col * CELL_SIZE;
		float y = HEADER_H + (float)row * CELL_SIZE - emojiScrollY;

		if (y + CELL_SIZE < HEADER_H || y > 240) {
			continue;
		}

		bool isReacted = (activeMsgReactedHexes.count(allCodepoints[globalIdx]) > 0);

		bool isSelected = (i == (size_t)emojiIndex);
		if (isSelected) {
			drawRoundedRect(x + 1, y + 1, 0.41f, CELL_SIZE - 2, CELL_SIZE - 2, 4.0f, C2D_Color32(110, 110, 115, 255));
		}

		if (isReacted) {
			float pad = isSelected ? 3.0f : 2.0f;
			drawRoundedRect(x + pad, y + pad, isSelected ? 0.415f : 0.405f, CELL_SIZE - pad * 2, CELL_SIZE - pad * 2,
			                3.0f, ScreenManager::colorSelection() & 0xFFFFFF88);
		}

		EmojiManager::EmojiInfo info = emojiMgr.getTwemojiInfo(allCodepoints[globalIdx]);
		if (info.tex) {
			float scale = EMOJI_SIZE / info.originalW;
			float dX = x + (CELL_SIZE - EMOJI_SIZE) / 2.0f;
			float dY = y + (CELL_SIZE - EMOJI_SIZE) / 2.0f;
			Tex3DS_SubTexture sub = {(u16)info.originalW,
			                         (u16)info.originalH,
			                         0.0f,
			                         1.0f,
			                         (float)info.originalW / info.tex->width,
			                         1.0f - (float)info.originalH / info.tex->height};
			C2D_DrawImageAt({info.tex, &sub}, dX, dY, 0.42f, nullptr, scale, scale);
		} else {
			drawRoundedRect(x + 5, y + 5, 0.415f, CELL_SIZE - 10, CELL_SIZE - 10, 4.0f, C2D_Color32(50, 50, 55, 255));
		}
	}

	int rowsCount = (list.size() + emojisPerRow - 1) / emojisPerRow;
	float totalH = rowsCount * CELL_SIZE;
	if (totalH > VISIBLE_H) {
		float barH = std::max(10.0f, (VISIBLE_H / totalH) * VISIBLE_H);
		float barY = HEADER_H + (emojiScrollY / (totalH - VISIBLE_H)) * (VISIBLE_H - barH);
		drawRoundedRect(316, barY, 0.49f, 3, barH, 1.5f, C2D_Color32(150, 150, 150, 120));
	}
}

} // namespace UI
