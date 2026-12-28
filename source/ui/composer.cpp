#include "ui/composer.h"
#include "core/config.h"
#include "core/i18n.h"
#include "discord/discord_client.h"
#include "ui/emoji_manager.h"
#include "ui/emoji_picker.h"
#include "ui/markdown_renderer.h"
#include "ui/screen_manager.h"
#include "utils/redraw.h"
#include "utils/utf8_utils.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace UI {

namespace {

// bottom screen geometry
constexpr float FIELD_X = 2.0f;
constexpr float FIELD_Y = 2.0f;
constexpr float FIELD_W = 316.0f;
constexpr float FIELD_H = 50.0f;
constexpr float TEXT_X = 8.0f;
constexpr float TEXT_Y = 17.0f;
constexpr float TEXT_W = 300.0f;
constexpr float LINE_H = 12.0f;
constexpr int VISIBLE_LINES = 3;
constexpr float TEXT_SCALE = 0.42f;
constexpr float TOOLBAR_Y = 55.0f;
constexpr float TOOLBAR_H = 19.0f;
constexpr float KEYS_TOP = 77.0f;
constexpr float KEY_H = 29.0f;
constexpr float GAP = 3.0f;
constexpr float KEYS_LEFT = 4.0f;
constexpr float KEYS_W = 312.0f;
constexpr size_t MAX_CODEPOINTS = 2000;
constexpr u64 REPEAT_DELAY_MS = 400;
constexpr u64 REPEAT_EVERY_MS = 55;
constexpr u64 TYPING_EVERY_MS = 8000;

// server emoji grid
constexpr int SE_COLS = 8;
constexpr float SE_CELL = 38.0f;
constexpr float SE_TOP = 26.0f;
constexpr float SE_BOTTOM = 218.0f;

size_t countCodepoints(const std::string &s) {
	size_t n = 0;
	for (unsigned char c : s) {
		n += (c & 0xC0) != 0x80;
	}
	return n;
}

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
	return s;
}

std::string upper(const std::string &s) {
	// ASCII and the Latin-1 letters of the layouts
	if (s.size() == 1) {
		return std::string(1, (char)toupper((unsigned char)s[0]));
	}
	static const std::pair<const char *, const char *> MAP[] = {
	    {"é", "É"}, {"è", "È"}, {"à", "À"}, {"ç", "Ç"}, {"ù", "Ù"}, {"ê", "Ê"}, {"â", "Â"},
	    {"ä", "Ä"}, {"ë", "Ë"}, {"î", "Î"}, {"ï", "Ï"}, {"ô", "Ô"}, {"ö", "Ö"}, {"û", "Û"},
	    {"ü", "Ü"}, {"œ", "Œ"}, {"ñ", "Ñ"}, {"æ", "Æ"}};
	for (const auto &m : MAP) {
		if (s == m.first) {
			return m.second;
		}
	}
	return s;
}

void replaceAll(std::string &s, const std::string &from, const std::string &to) {
	if (from.empty()) {
		return;
	}
	for (size_t pos = s.find(from); pos != std::string::npos; pos = s.find(from, pos + to.size())) {
		s.replace(pos, from.size(), to);
	}
}

std::string trim(const std::string &s) {
	const size_t a = s.find_first_not_of(" \n\r\t");
	if (a == std::string::npos) {
		return "";
	}
	return s.substr(a, s.find_last_not_of(" \n\r\t") - a + 1);
}

void drawShiftIcon(float cx, float cy, u32 color, bool locked) {
	C2D_DrawTriangle(cx, cy - 7, color, cx - 7, cy, color, cx + 7, cy, color, 0.72f);
	C2D_DrawRectSolid(cx - 3, cy, 0.72f, 6, 5, color);
	if (locked) {
		C2D_DrawRectSolid(cx - 6, cy + 7, 0.72f, 12, 2, color);
	}
}

void drawBackspaceIcon(float cx, float cy, u32 color) {
	C2D_DrawTriangle(cx - 10, cy, color, cx - 4, cy - 6, color, cx - 4, cy + 6, color, 0.72f);
	C2D_DrawRectSolid(cx - 4, cy - 6, 0.72f, 13, 12, color);
}

void drawNewlineIcon(float cx, float cy, u32 color) {
	C2D_DrawRectSolid(cx + 4, cy - 6, 0.72f, 2, 8, color);
	C2D_DrawRectSolid(cx - 4, cy + 1, 0.72f, 10, 2, color);
	C2D_DrawTriangle(cx - 8, cy + 2, color, cx - 3, cy - 2, color, cx - 3, cy + 6, color, 0.72f);
}

void drawSendIcon(float cx, float cy, u32 color) {
	C2D_DrawTriangle(cx - 8, cy - 7, color, cx + 9, cy, color, cx - 8, cy + 7, color, 0.72f);
	C2D_DrawTriangle(cx - 8, cy - 7, color, cx - 3, cy, color, cx - 8, cy + 7, color, 0.73f);
}

void centeredLabel(float x, float y, float w, float h, float scale, u32 color, const std::string &label) {
	const float tw = measureText(label, scale, scale);
	drawText(x + (w - tw) / 2.0f, y + (h - 30.0f * scale) / 2.0f, 0.72f, scale, scale, color, label);
}

} // namespace

Composer::Composer() {
	picker = std::make_unique<EmojiPicker>();
	picker->setOnEmojiSelected([this](const std::string &emoji) { insertText(emoji); });
	picker->setOnClosed([this]() {
		layout = Layout::LETTERS;
		picker->reset();
	});
	gifPicker.onClose = [this]() { layout = Layout::LETTERS; };
	gifPicker.onSendDraft = [this]() { send(); };
	gifPicker.onGif = [this](const Discord::Gif &gif) {
		auto keep = onCancel;
		auto cb = onSendGif;
		const std::string draft = text;
		close();
		if (keep) {
			keep(draft);
		}
		if (cb) {
			cb(gif);
		}
	};
	gifPicker.onSticker = [this](const Discord::Sticker &sticker) {
		auto keep = onCancel;
		auto cb = onSendSticker;
		const std::string draft = text;
		close();
		if (keep) {
			keep(draft);
		}
		if (cb) {
			cb(sticker.id);
		}
	};
}

void Composer::openGifPicker(bool stickers) {
	if (currentPurpose == Purpose::EDIT) {
		ScreenManager::getInstance().showToast(TR("picker.not_in_edit"));
		return;
	}
	layout = stickers ? Layout::STICKER : Layout::GIF;
	gifPicker.open(stickers ? GifStickerPicker::Mode::STICKER : GifStickerPicker::Mode::GIF, guildId);
}

Composer::~Composer() = default;

void Composer::open(Purpose purpose, const std::string &initial, const std::string &context,
                    const std::string &guild, std::vector<Candidate> people) {
	opened = true;
	currentPurpose = purpose;
	contextLabel = context;
	guildId = guild;
	text = initial;
	cursor = text.size();
	layout = Layout::LETTERS;
	shift = text.empty();
	capsLock = false;
	focusRow = 2;
	focusCol = 0;
	heldRow = heldCol = -1;
	repeatKey = 0;
	firstLine = 0;
	candidates = std::move(people);
	suggestions.clear();
	substitutions.clear();
	lastTypingSent = 0;
	const std::string lang = Config::getInstance().getLanguage();
	azerty = lang.rfind("fr", 0) == 0;
	layoutDirty = true;
	picker->reset();
	Utils::requestRedraw();
}

void Composer::close() {
	opened = false;
	layout = Layout::LETTERS;
	heldRow = heldCol = -1;
	repeatKey = 0;
	Utils::requestRedraw();
}

bool Composer::isAnimating() const {
	if (!opened) {
		return false;
	}
	if (layout == Layout::EMOJI && picker->isAnimating()) {
		return true;
	}
	if (layout == Layout::SERVER_EMOJI && !serverEmojis->loaded) {
		return true;
	}
	if ((layout == Layout::GIF || layout == Layout::STICKER) && gifPicker.isLoading()) {
		return true;
	}
	return heldRow >= 0 || repeatKey != 0;
}

// ---- layouts ----------------------------------------------------------------------------------

std::vector<std::vector<Composer::Key>> Composer::rows() const {
	std::vector<std::vector<Key>> r;
	auto chars = [this](const char *list, bool letters) {
		std::vector<Key> row;
		const std::string s = list;
		for (size_t i = 0; i < s.size();) {
			size_t next = i;
			Utils::Utf8::decodeNext(s, next);
			std::string ch = s.substr(i, next - i);
			if (ch != " ") {
				if (letters && (shift || capsLock)) {
					ch = upper(ch);
				}
				row.push_back({ch, ch, Action::INSERT, 1.0f});
			}
			i = next;
		}
		return row;
	};
	const bool fr = azerty;
	std::vector<Key> control = {
	    {layout == Layout::LETTERS ? "?123" : "ABC", "", layout == Layout::LETTERS ? Action::TO_SYMBOLS : Action::TO_LETTERS,
	     1.4f},
	    {"", "", Action::EMOJI, 1.1f},
	    {",", ",", Action::INSERT, 0.9f},
	    {fr ? "espace" : "space", " ", Action::SPACE, 3.6f},
	    {".", ".", Action::INSERT, 0.9f},
	    {"", "\n", Action::NEWLINE, 1.1f},
	    {"", "", Action::SEND, 1.5f}};

	switch (layout) {
	case Layout::SYMBOLS: {
		r.push_back(chars("1234567890", false));
		r.push_back(chars("@#€&_-()=%", false));
		r.push_back(chars("\"*':/!?+;$", false));
		std::vector<Key> row3 = {{"=\\<", "", Action::TO_SYMBOLS2, 1.5f}};
		for (auto &k : chars("éèàçùêâ", true)) {
			row3.push_back(k);
		}
		row3.push_back({"", "", Action::BACKSPACE, 1.5f});
		r.push_back(row3);
		break;
	}
	case Layout::SYMBOLS2: {
		r.push_back(chars("~`|\\<>{}[]", false));
		r.push_back(chars("^°§£¥•…«»¿", false));
		r.push_back(chars("äëîïôöûüœñ", true));
		std::vector<Key> row3 = {{"?123", "", Action::TO_SYMBOLS, 1.5f}};
		for (auto &k : chars("æß¡÷×±¬", true)) {
			row3.push_back(k);
		}
		row3.push_back({"", "", Action::BACKSPACE, 1.5f});
		r.push_back(row3);
		break;
	}
	default: {
		r.push_back(chars("1234567890", false));
		r.push_back(chars(fr ? "azertyuiop" : "qwertyuiop", true));
		r.push_back(chars(fr ? "qsdfghjklm" : "asdfghjkl'", true));
		std::vector<Key> row3 = {{"", "", Action::SHIFT, 1.5f}};
		for (auto &k : chars(fr ? "wxcvbn'" : "zxcvbnm", true)) {
			row3.push_back(k);
		}
		row3.push_back({"", "", Action::BACKSPACE, 1.5f});
		r.push_back(row3);
		break;
	}
	}
	r.push_back(control);
	return r;
}

std::vector<std::string> Composer::toolbarLabels() const {
	if (!suggestions.empty()) {
		std::vector<std::string> out;
		for (const Candidate *c : suggestions) {
			out.push_back("@" + c->display);
		}
		return out;
	}
	return {"B", "I", "S", "U", "</>", "||", "@", ":)", "GIF", "Stk", "3DS", "+"};
}

// ---- geometry ---------------------------------------------------------------------------------

void Composer::toolbarRect(int index, float &x, float &y, float &w, float &h) const {
	const int count = (int)toolbarLabels().size();
	w = (KEYS_W - GAP * (count - 1)) / count;
	x = KEYS_LEFT + index * (w + GAP);
	y = TOOLBAR_Y;
	h = TOOLBAR_H;
}

void Composer::keyRect(const std::vector<std::vector<Key>> &r, int row, int col, float &x, float &y, float &w,
                       float &h) const {
	const auto &keys = r[row];
	float total = 0;
	for (const Key &k : keys) {
		total += k.weight;
	}
	const float unit = (KEYS_W - GAP * (keys.size() - 1)) / total;
	x = KEYS_LEFT;
	for (int i = 0; i < col; i++) {
		x += keys[i].weight * unit + GAP;
	}
	w = keys[col].weight * unit;
	y = KEYS_TOP + row * (KEY_H + GAP);
	h = KEY_H;
}

bool Composer::hitTest(int px, int py, int &row, int &col) const {
	if (py >= TOOLBAR_Y - 1 && py < TOOLBAR_Y + TOOLBAR_H + 1) {
		const int count = (int)toolbarLabels().size();
		for (int i = 0; i < count; i++) {
			float x, y, w, h;
			toolbarRect(i, x, y, w, h);
			if (px >= x - 1 && px <= x + w + 1) {
				row = 0;
				col = i;
				return true;
			}
		}
		return false;
	}
	if (py < KEYS_TOP - 1) {
		return false;
	}
	const auto r = rows();
	const int keyRow = (int)((py - KEYS_TOP + GAP / 2) / (KEY_H + GAP));
	if (keyRow < 0 || keyRow >= (int)r.size()) {
		return false;
	}
	for (int c = 0; c < (int)r[keyRow].size(); c++) {
		float x, y, w, h;
		keyRect(r, keyRow, c, x, y, w, h);
		if (px >= x - GAP / 2 && px <= x + w + GAP / 2) {
			row = keyRow + 1;
			col = c;
			return true;
		}
	}
	return false;
}

void Composer::moveFocus(int dRow, int dCol) {
	const auto r = rows();
	const int rowCount = (int)r.size() + 1;
	auto rowLen = [&](int row) { return row == 0 ? (int)toolbarLabels().size() : (int)r[row - 1].size(); };
	auto centerX = [&](int row, int col) {
		float x, y, w, h;
		if (row == 0) {
			toolbarRect(col, x, y, w, h);
		} else {
			keyRect(r, row - 1, col, x, y, w, h);
		}
		return x + w / 2.0f;
	};
	if (dCol != 0) {
		const int len = rowLen(focusRow);
		focusCol = (focusCol + dCol + len) % len;
	}
	if (dRow != 0) {
		const float cx = centerX(focusRow, std::min(focusCol, rowLen(focusRow) - 1));
		focusRow = (focusRow + dRow + rowCount) % rowCount;
		int best = 0;
		float bestDist = 1e9f;
		for (int c = 0; c < rowLen(focusRow); c++) {
			const float d = std::fabs(centerX(focusRow, c) - cx);
			if (d < bestDist) {
				bestDist = d;
				best = c;
			}
		}
		focusCol = best;
	}
}

void Composer::activateFocus() {
	if (focusRow == 0) {
		pressToolbar(focusCol);
		return;
	}
	const auto r = rows();
	if (focusRow - 1 < (int)r.size() && focusCol < (int)r[focusRow - 1].size()) {
		press(r[focusRow - 1][focusCol]);
	}
}

// ---- text editing -----------------------------------------------------------------------------

size_t Composer::clusterEnd(size_t pos) const {
	if (pos >= text.size()) {
		return text.size();
	}
	size_t next = pos;
	const uint32_t cp = Utils::Utf8::decodeNext(text, next);
	if (Utils::Utf8::isEmoji(cp)) {
		size_t p = pos;
		Utils::Utf8::getEmojiSequence(text, p);
		return std::max(p, next);
	}
	if (next < text.size()) {
		size_t after = next;
		const uint32_t following = Utils::Utf8::decodeNext(text, after);
		if (following == 0xFE0F || following == 0x20E3) {
			return after;
		}
	}
	return next;
}

size_t Composer::clusterStartBefore(size_t pos) const {
	size_t last = 0;
	for (size_t i = 0; i < pos && i < text.size();) {
		last = i;
		const size_t e = clusterEnd(i);
		if (e >= pos) {
			break;
		}
		i = e;
	}
	return last;
}

float Composer::clusterWidth(const std::string &cluster) {
	auto it = widthCache.find(cluster);
	if (it != widthCache.end()) {
		return it->second;
	}
	const float w = cluster == "\t" ? 12.0f : measureRichText(cluster, TEXT_SCALE, TEXT_SCALE);
	if (widthCache.size() > 512) {
		widthCache.clear();
	}
	widthCache[cluster] = w;
	return w;
}

void Composer::relayout() {
	if (!layoutDirty) {
		return;
	}
	layoutDirty = false;
	lines.clear();
	Line cur;
	float w = 0;
	for (size_t i = 0; i < text.size();) {
		if (text[i] == '\n') {
			cur.end = i;
			lines.push_back(cur);
			cur.start = i + 1;
			w = 0;
			i++;
			continue;
		}
		const size_t e = clusterEnd(i);
		const float cw = clusterWidth(text.substr(i, e - i));
		if (w + cw > TEXT_W && i > cur.start) {
			cur.end = i;
			lines.push_back(cur);
			cur.start = i;
			w = 0;
		}
		w += cw;
		i = e;
	}
	cur.end = text.size();
	lines.push_back(cur);
}

int Composer::cursorLine() const {
	for (int i = (int)lines.size() - 1; i >= 0; i--) {
		if (cursor >= lines[i].start) {
			return i;
		}
	}
	return 0;
}

float Composer::lineWidthTo(const Line &line, size_t pos) {
	float w = 0;
	for (size_t i = line.start; i < pos && i < line.end;) {
		const size_t e = clusterEnd(i);
		w += clusterWidth(text.substr(i, e - i));
		i = e;
	}
	return w;
}

void Composer::changed() {
	layoutDirty = true;
	refreshSuggestions();
	const u64 now = osGetTime();
	if (!text.empty() && now - lastTypingSent > TYPING_EVERY_MS) {
		lastTypingSent = now;
		if (onTyping) {
			onTyping();
		}
	}
	Utils::requestRedraw();
}

void Composer::insertText(const std::string &s) {
	if (countCodepoints(text) + countCodepoints(s) > MAX_CODEPOINTS) {
		ScreenManager::getInstance().showToast(TR("composer.too_long"));
		return;
	}
	text.insert(cursor, s);
	cursor += s.size();
	changed();
}

void Composer::wrap(const std::string &marker) {
	insertText(marker + marker);
	cursor -= marker.size();
	layoutDirty = true;
}

void Composer::backspace() {
	if (cursor == 0) {
		return;
	}
	const size_t start = clusterStartBefore(cursor);
	text.erase(start, cursor - start);
	cursor = start;
	changed();
}

void Composer::moveCursor(int delta) {
	if (delta < 0 && cursor > 0) {
		cursor = clusterStartBefore(cursor);
	} else if (delta > 0 && cursor < text.size()) {
		cursor = clusterEnd(cursor);
	}
	refreshSuggestions();
	Utils::requestRedraw();
}

void Composer::moveCursorVertical(int delta) {
	relayout();
	const int line = cursorLine();
	const int target = line + delta;
	if (target < 0 || target >= (int)lines.size()) {
		cursor = delta < 0 ? 0 : text.size();
		Utils::requestRedraw();
		return;
	}
	const float x = lineWidthTo(lines[line], cursor);
	const Line &t = lines[target];
	float w = 0;
	size_t best = t.start;
	for (size_t i = t.start; i < t.end;) {
		const size_t e = clusterEnd(i);
		const float cw = clusterWidth(text.substr(i, e - i));
		if (w + cw / 2.0f > x) {
			break;
		}
		w += cw;
		i = e;
		best = i;
	}
	cursor = best;
	refreshSuggestions();
	Utils::requestRedraw();
}

void Composer::setCursorFromTouch(int px, int py) {
	relayout();
	int line = firstLine + (int)((py - TEXT_Y) / LINE_H);
	line = std::clamp(line, 0, (int)lines.size() - 1);
	const Line &t = lines[line];
	float w = 0;
	size_t best = t.start;
	for (size_t i = t.start; i < t.end;) {
		const size_t e = clusterEnd(i);
		const float cw = clusterWidth(text.substr(i, e - i));
		if (TEXT_X + w + cw / 2.0f > px) {
			break;
		}
		w += cw;
		i = e;
		best = i;
	}
	cursor = best;
	refreshSuggestions();
	Utils::requestRedraw();
}

void Composer::refreshSuggestions() {
	const bool hadSuggestions = !suggestions.empty();
	suggestions.clear();
	size_t start = cursor;
	while (start > 0 && text[start - 1] != ' ' && text[start - 1] != '\n') {
		start--;
	}
	if (start < cursor && text[start] == '@') {
		const std::string prefix = lower(text.substr(start + 1, cursor - start - 1));
		for (const Candidate &c : candidates) {
			if (lower(c.display).rfind(prefix, 0) == 0 || lower(c.username).rfind(prefix, 0) == 0) {
				suggestions.push_back(&c);
				if (suggestions.size() >= 4) {
					break;
				}
			}
		}
	}
	if (hadSuggestions != !suggestions.empty() && focusRow == 0) {
		focusCol = 0;
	}
}

void Composer::applySuggestion(const Candidate &c) {
	size_t start = cursor;
	while (start > 0 && text[start - 1] != ' ' && text[start - 1] != '\n') {
		start--;
	}
	const std::string display = "@" + c.display;
	text.replace(start, cursor - start, display + " ");
	cursor = start + display.size() + 1;
	const std::string token = "<@" + c.userId + ">";
	if (std::none_of(substitutions.begin(), substitutions.end(),
	                 [&](const auto &s) { return s.first == display; })) {
		substitutions.push_back({display, token});
	}
	changed();
}

std::string Composer::expanded(bool forPreview) const {
	std::string out = text;
	// Longest first so that "@Ann Lee" is not cut by "@Ann".
	std::vector<std::pair<std::string, std::string>> subs = substitutions;
	std::sort(subs.begin(), subs.end(),
	          [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
	for (const auto &s : subs) {
		if (forPreview && s.first[0] == '@') {
			continue;
		}
		replaceAll(out, s.first, s.second);
	}
	return out;
}

void Composer::send() {
	const std::string content = trim(expanded(false));
	if (content.empty()) {
		return;
	}
	auto cb = onSend;
	close();
	text.clear();
	cursor = 0;
	if (cb) {
		cb(content);
	}
}

void Composer::openSystemKeyboard() {
	SwkbdState swkbd;
	static char buf[8001];
	buf[0] = '\0';
	swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, 2000);
	swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT | SWKBD_DARKEN_TOP_SCREEN | SWKBD_ALLOW_HOME | SWKBD_ALLOW_RESET |
	                             SWKBD_ALLOW_POWER | SWKBD_MULTILINE);
	swkbdSetInitialText(&swkbd, text.c_str());
	swkbdSetHintText(&swkbd, TR("common.message_hint").c_str());
	swkbdSetButton(&swkbd, SWKBD_BUTTON_LEFT, TR("common.cancel").c_str(), true);
	swkbdSetButton(&swkbd, SWKBD_BUTTON_RIGHT, TR("common.confirm").c_str(), true);
	if (swkbdInputText(&swkbd, buf, sizeof(buf)) == SWKBD_BUTTON_RIGHT) {
		text = buf;
		cursor = text.size();
		changed();
	}
}

// ---- actions ----------------------------------------------------------------------------------

void Composer::press(const Key &key) {
	switch (key.action) {
	case Action::INSERT: {
		insertText(key.insert);
		if (shift && !capsLock && layout == Layout::LETTERS) {
			shift = false;
		}
		// After a sentence, start the next one with a capital.
		if (layout == Layout::SYMBOLS && (key.insert == "." || key.insert == "!" || key.insert == "?")) {
			shift = true;
		}
		break;
	}
	case Action::SPACE:
		insertText(" ");
		if (cursor >= 2 && (text[cursor - 2] == '.' || text[cursor - 2] == '!' || text[cursor - 2] == '?')) {
			shift = true;
		}
		break;
	case Action::NEWLINE:
		insertText("\n");
		shift = true;
		break;
	case Action::SHIFT: {
		const u64 now = osGetTime();
		if (capsLock) {
			capsLock = shift = false;
		} else if (shift && now - lastShiftTap < 400) {
			capsLock = true;
		} else {
			shift = !shift;
		}
		lastShiftTap = now;
		break;
	}
	case Action::BACKSPACE:
		backspace();
		break;
	case Action::TO_LETTERS:
		layout = Layout::LETTERS;
		break;
	case Action::TO_SYMBOLS:
		layout = Layout::SYMBOLS;
		break;
	case Action::TO_SYMBOLS2:
		layout = Layout::SYMBOLS2;
		break;
	case Action::EMOJI:
		layout = Layout::EMOJI;
		picker->reset();
		lastPickerCategory = -1;
		break;
	case Action::SEND:
		send();
		return;
	}
	// The key under the cursor may have changed meaning (layout switch).
	const auto r = rows();
	if (focusRow > (int)r.size()) {
		focusRow = (int)r.size();
	}
	if (focusRow > 0 && focusCol >= (int)r[focusRow - 1].size()) {
		focusCol = (int)r[focusRow - 1].size() - 1;
	}
	Utils::requestRedraw();
}

void Composer::pressToolbar(int index) {
	if (!suggestions.empty()) {
		if (index >= 0 && index < (int)suggestions.size()) {
			applySuggestion(*suggestions[index]);
		}
		return;
	}
	switch (index) {
	case 0:
		wrap("**");
		break;
	case 1:
		wrap("*");
		break;
	case 2:
		wrap("~~");
		break;
	case 3:
		wrap("__");
		break;
	case 4:
		wrap("`");
		break;
	case 5:
		wrap("||");
		break;
	case 6:
		insertText((cursor > 0 && text[cursor - 1] != ' ' && text[cursor - 1] != '\n') ? " @" : "@");
		if (candidates.empty()) {
			ScreenManager::getInstance().showToast(TR("composer.no_people"));
		}
		break;
	case 7:
		openServerEmojis();
		break;
	case 8:
		openGifPicker(false);
		break;
	case 9:
		openGifPicker(true);
		break;
	case 10:
		openSystemKeyboard();
		break;
	case 11: {
		auto cb = onAttach;
		const std::string draft = text;
		close();
		if (cb) {
			cb(draft);
		}
		break;
	}
	default:
		break;
	}
}

// ---- server emojis ----------------------------------------------------------------------------

void Composer::openServerEmojis() {
	if (guildId.empty()) {
		ScreenManager::getInstance().showToast(TR("composer.no_server_emoji"));
		return;
	}
	layout = Layout::SERVER_EMOJI;
	serverIndex = 0;
	serverScroll = 0.0f;
	auto state = serverEmojis;
	{
		std::lock_guard<std::mutex> lock(state->mutex);
		if (state->guildId == guildId && (state->loaded || state->loading)) {
			return;
		}
		state->guildId = guildId;
		state->loaded = false;
		state->loading = true;
		state->emojis.clear();
	}
	// Not under the lock: the callback runs synchronously when the request cannot be made.
	const std::string gid = guildId;
	Discord::DiscordClient::getInstance().fetchGuildEmojis(gid, [state, gid](const std::vector<Discord::Emoji> &list) {
		std::lock_guard<std::mutex> resultLock(state->mutex);
		if (state->guildId != gid) {
			return;
		}
		state->emojis = list;
		state->loaded = true;
		state->loading = false;
		Utils::requestRedraw();
	});
}

void Composer::updateServerEmojis(u32 kDown, u32 kHeld) {
	(void)kHeld;
	std::vector<Discord::Emoji> list;
	{
		std::lock_guard<std::mutex> lock(serverEmojis->mutex);
		list = serverEmojis->emojis;
	}
	const int count = (int)list.size();
	if (kDown & (KEY_B | KEY_X)) {
		layout = Layout::LETTERS;
		return;
	}
	if (kDown & KEY_Y) {
		send();
		return;
	}
	if (count == 0) {
		return;
	}
	if (kDown & KEY_RIGHT) {
		serverIndex = std::min(count - 1, serverIndex + 1);
	}
	if (kDown & KEY_LEFT) {
		serverIndex = std::max(0, serverIndex - 1);
	}
	if (kDown & KEY_DOWN) {
		serverIndex = std::min(count - 1, serverIndex + SE_COLS);
	}
	if (kDown & KEY_UP) {
		serverIndex = std::max(0, serverIndex - SE_COLS);
	}
	int chosen = -1;
	if (kDown & KEY_A) {
		chosen = serverIndex;
	}
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		if (t.py >= SE_TOP && t.py < SE_BOTTOM) {
			const int col = (int)((t.px - 8) / SE_CELL);
			const int row = (int)((t.py - SE_TOP + serverScroll) / SE_CELL);
			const int idx = row * SE_COLS + col;
			if (col >= 0 && col < SE_COLS && idx >= 0 && idx < count) {
				chosen = idx;
				serverIndex = idx;
			}
		} else if (t.py >= SE_BOTTOM) {
			layout = Layout::LETTERS;
			return;
		}
	}
	// keep the cursor visible
	const float rowTop = (serverIndex / SE_COLS) * SE_CELL;
	if (rowTop < serverScroll) {
		serverScroll = rowTop;
	} else if (rowTop + SE_CELL > serverScroll + (SE_BOTTOM - SE_TOP)) {
		serverScroll = rowTop + SE_CELL - (SE_BOTTOM - SE_TOP);
	}
	if (chosen >= 0) {
		const Discord::Emoji &e = list[chosen];
		const std::string display = ":" + e.name + ":";
		const std::string token = std::string(e.animated ? "<a:" : "<:") + e.name + ":" + e.id + ">";
		if (std::none_of(substitutions.begin(), substitutions.end(),
		                 [&](const auto &s) { return s.first == display; })) {
			substitutions.push_back({display, token});
		}
		insertText(display);
	}
}

void Composer::renderServerEmojis() {
	drawText(8.0f, 6.0f, 0.6f, 0.48f, 0.48f, ScreenManager::colorText(), TR("composer.server_emoji"));
	std::vector<Discord::Emoji> list;
	bool loaded;
	{
		std::lock_guard<std::mutex> lock(serverEmojis->mutex);
		list = serverEmojis->emojis;
		loaded = serverEmojis->loaded;
	}
	if (!loaded) {
		drawCenteredText(110.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), TR("common.loading"), 320.0f);
	} else if (list.empty()) {
		drawCenteredText(110.0f, 0.6f, 0.5f, 0.5f, ScreenManager::colorTextMuted(), TR("composer.no_server_emoji"),
		                 320.0f);
	}
	for (int i = 0; i < (int)list.size(); i++) {
		const float x = 8.0f + (i % SE_COLS) * SE_CELL;
		const float y = SE_TOP + (i / SE_COLS) * SE_CELL - serverScroll;
		if (y + SE_CELL < SE_TOP || y > SE_BOTTOM) {
			continue;
		}
		if (i == serverIndex) {
			drawRoundedRect(x + 1, y + 1, 0.6f, SE_CELL - 2, SE_CELL - 2, 6.0f, ScreenManager::colorSelection());
		}
		EmojiManager::EmojiInfo info = EmojiManager::getInstance().getEmojiInfo(list[i].id, list[i].animated);
		if (info.tex && info.originalW > 0) {
			const float size = 28.0f;
			Tex3DS_SubTexture sub = {(u16)info.originalW, (u16)info.originalH, 0.0f, 1.0f,
			                         (float)info.originalW / info.tex->width,
			                         1.0f - (float)info.originalH / info.tex->height};
			C2D_Image img = {info.tex, &sub};
			C2D_DrawImageAt(img, x + 5, y + 5, 0.62f, nullptr, size / info.originalW, size / info.originalH);
		} else {
			EmojiManager::getInstance().prefetchEmoji(list[i].id, list[i].animated);
			drawText(x + 4, y + 12, 0.62f, 0.3f, 0.3f, ScreenManager::colorTextMuted(), list[i].name.substr(0, 6));
		}
	}
	// covers the rows scrolled under the header / hints
	C2D_DrawRectSolid(0, 0, 0.65f, 320, SE_TOP - 2, ScreenManager::colorBackgroundDark());
	drawText(8.0f, 6.0f, 0.7f, 0.48f, 0.48f, ScreenManager::colorText(), TR("composer.server_emoji"));
	C2D_DrawRectSolid(0, SE_BOTTOM, 0.7f, 320, 240 - SE_BOTTOM, ScreenManager::colorBackgroundDark());
	std::string name;
	if (serverIndex >= 0 && serverIndex < (int)list.size()) {
		name = ":" + list[serverIndex].name + ":   ";
	}
	drawText(8.0f, SE_BOTTOM + 5, 0.75f, 0.4f, 0.4f, ScreenManager::colorTextMuted(),
	         name + " " + TR("common.select") + "   " + TR("common.back") + "   " +
	             TR("common.send"));
}

// ---- update -----------------------------------------------------------------------------------

void Composer::update(u32 kDown, u32 kHeld, u32 kUp) {
	if (!opened) {
		return;
	}
	if (kDown) {
		Utils::requestRedraw();
	}

	if (layout == Layout::EMOJI) {
		if (kDown & KEY_Y) {
			send();
			return;
		}
		if (kDown & (KEY_X | KEY_SELECT)) {
			layout = Layout::LETTERS;
			return;
		}
		circlePosition circle;
		hidCircleRead(&circle);
		picker->update(kDown, kHeld, kUp, circle);
		if (picker->getCurrentCategory() != lastPickerCategory) {
			lastPickerCategory = picker->getCurrentCategory();
			std::unordered_set<std::string> keep = visibleEmojis ? visibleEmojis() : std::unordered_set<std::string>();
			for (size_t i = 0; i < text.size();) {
				size_t next = i;
				const uint32_t cp = Utils::Utf8::decodeNext(text, next);
				if (Utils::Utf8::isEmoji(cp)) {
					keep.insert(Utils::Utf8::utf8ToHex(Utils::Utf8::getEmojiSequence(text, i)));
				} else {
					i = next;
				}
			}
			EmojiManager::getInstance().onCategoryChanged(keep);
		}
		return;
	}
	if (layout == Layout::SERVER_EMOJI) {
		updateServerEmojis(kDown, kHeld);
		return;
	}
	if (layout == Layout::GIF || layout == Layout::STICKER) {
		gifPicker.update(kDown, kHeld);
		return;
	}

	const u64 now = osGetTime();

	// touch
	if (kDown & KEY_TOUCH) {
		touchPosition t;
		hidTouchRead(&t);
		if (t.py < FIELD_Y + FIELD_H) {
			if (t.px > FIELD_X + FIELD_W - 22 && t.py < FIELD_Y + 15) {
				// close (x) button: keep the draft
				const std::string draft = text;
				auto cb = onCancel;
				close();
				if (cb) {
					cb(draft);
				}
				return;
			}
			setCursorFromTouch(t.px, t.py);
		} else {
			int row, col;
			if (hitTest(t.px, t.py, row, col)) {
				focusRow = row;
				focusCol = col;
				heldRow = row;
				heldCol = col;
				heldSince = lastRepeat = now;
				activateFocus();
				if (!opened) {
					return;
				}
			}
		}
	} else if (!(kHeld & KEY_TOUCH)) {
		heldRow = heldCol = -1;
	} else if (heldRow > 0 && now - heldSince > REPEAT_DELAY_MS && now - lastRepeat > REPEAT_EVERY_MS) {
		// held key repeats (backspace and space only, like a phone keyboard)
		const auto r = rows();
		if (heldRow - 1 < (int)r.size() && heldCol < (int)r[heldRow - 1].size()) {
			const Key &k = r[heldRow - 1][heldCol];
			if (k.action == Action::BACKSPACE || k.action == Action::SPACE) {
				press(k);
			}
		}
		lastRepeat = now;
	}

	// buttons
	if (kDown & KEY_SELECT) {
		const std::string draft = text;
		auto cb = onCancel;
		close();
		if (cb) {
			cb(draft);
		}
		return;
	}
	if (kDown & KEY_Y) {
		send();
		return;
	}
	if (kDown & KEY_X) {
		layout = layout == Layout::LETTERS ? Layout::SYMBOLS : layout == Layout::SYMBOLS ? Layout::EMOJI
		                                                                                 : Layout::LETTERS;
		if (layout == Layout::EMOJI) {
			picker->reset();
			lastPickerCategory = -1;
		}
		moveFocus(0, 0);
		return;
	}
	if (kDown & KEY_UP) {
		moveFocus(-1, 0);
	}
	if (kDown & KEY_DOWN) {
		moveFocus(1, 0);
	}
	if (kDown & KEY_LEFT) {
		moveFocus(0, -1);
	}
	if (kDown & KEY_RIGHT) {
		moveFocus(0, 1);
	}
	if (kDown & KEY_A) {
		activateFocus();
		if (!opened) {
			return;
		}
	}

	// B: backspace, L/R: cursor, Circle Pad up/down: line - all repeat while held
	const u32 repeatable[] = {KEY_B, KEY_L, KEY_R, KEY_CPAD_UP, KEY_CPAD_DOWN};
	for (u32 key : repeatable) {
		bool fire = false;
		if (kDown & key) {
			repeatKey = key;
			heldSince = lastRepeat = now;
			fire = true;
		} else if ((kHeld & key) && repeatKey == key && now - heldSince > REPEAT_DELAY_MS &&
		           now - lastRepeat > REPEAT_EVERY_MS) {
			lastRepeat = now;
			fire = true;
		}
		if (fire) {
			switch (key) {
			case KEY_B:
				backspace();
				break;
			case KEY_L:
				moveCursor(-1);
				break;
			case KEY_R:
				moveCursor(1);
				break;
			case KEY_CPAD_UP:
				moveCursorVertical(-1);
				break;
			default:
				moveCursorVertical(1);
				break;
			}
		}
	}
	if (repeatKey && !(kHeld & repeatKey)) {
		repeatKey = 0;
	}
}

// ---- rendering --------------------------------------------------------------------------------

void Composer::renderTopPreview() {
	if (!opened) {
		return;
	}
	if (layout == Layout::GIF || layout == Layout::STICKER) {
		gifPicker.renderTop(); // the chosen GIF / sticker, big, before it is sent
		return;
	}
	const std::string content = expanded(true);
	std::string header;
	switch (currentPurpose) {
	case Purpose::REPLY:
		header = Core::I18n::format(TR("composer.replying_to"), contextLabel);
		break;
	case Purpose::EDIT:
		header = TR("composer.editing");
		break;
	default:
		header = contextLabel.empty() ? TR("composer.preview") : contextLabel;
		break;
	}
	constexpr size_t MAX_LINES = 7;
	float contentH = 14.0f;
	MarkdownRenderer::LayoutRef md;
	if (!content.empty()) {
		EmojiManager::getInstance().prefetchEmojisFromText(content);
		md = MarkdownRenderer::get(content, 384.0f, 0.45f);
		contentH = std::max(14.0f, MarkdownRenderer::heightOf(*md, MAX_LINES));
	}
	const float panelH = contentH + 34.0f;
	const float y0 = 240.0f - panelH;
	C2D_DrawRectSolid(0, y0, 0.9f, 400, panelH, ScreenManager::colorBackgroundDark());
	C2D_DrawRectSolid(0, y0, 0.91f, 400, 2, ScreenManager::colorAccent());
	drawText(8.0f, y0 + 4, 0.92f, 0.4f, 0.4f, ScreenManager::colorSelection(), header);
	if (md) {
		MarkdownRenderer::draw(*md, 8.0f, y0 + 18, 0.93f, ScreenManager::colorText(), MAX_LINES);
	} else {
		drawText(8.0f, y0 + 18, 0.92f, 0.45f, 0.45f, ScreenManager::colorTextMuted(), TR("common.message_hint"));
	}
	const std::string hints = " " + TR("common.send") + "   " + TR("composer.erase") + "   " +
	                          TR("composer.cursor") + "   " + TR("composer.keyboards") + "  SELECT " +
	                          TR("common.close");
	drawText(8.0f, 240.0f - 14.0f, 0.92f, 0.36f, 0.36f, ScreenManager::colorTextMuted(), hints);
}

void Composer::renderBottom(C3D_RenderTarget *target) {
	if (layout == Layout::EMOJI) {
		picker->render(target, nullptr);
		return;
	}
	C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, ScreenManager::colorBackgroundDark());
	if (layout == Layout::SERVER_EMOJI) {
		renderServerEmojis();
		return;
	}
	if (layout == Layout::GIF || layout == Layout::STICKER) {
		gifPicker.render();
		return;
	}

	// text field
	relayout();
	const int cl = cursorLine();
	if (cl < firstLine) {
		firstLine = cl;
	} else if (cl >= firstLine + VISIBLE_LINES) {
		firstLine = cl - VISIBLE_LINES + 1;
	}
	firstLine = std::clamp(firstLine, 0, std::max(0, (int)lines.size() - 1));
	drawRoundedRect(FIELD_X, FIELD_Y, 0.55f, FIELD_W, FIELD_H, 6.0f, ScreenManager::colorInput());
	std::string title;
	switch (currentPurpose) {
	case Purpose::REPLY:
		title = Core::I18n::format(TR("composer.replying_to"), contextLabel);
		break;
	case Purpose::EDIT:
		title = TR("composer.editing");
		break;
	default:
		title = TR("common.message_hint");
		break;
	}
	drawText(TEXT_X, FIELD_Y + 2, 0.6f, 0.36f, 0.36f, ScreenManager::colorTextMuted(),
	         getTruncatedText(title, 220.0f, 0.36f, 0.36f));
	const size_t cps = countCodepoints(text);
	if (cps > 0) {
		const std::string counter = std::to_string(cps) + "/" + std::to_string(MAX_CODEPOINTS);
		drawText(FIELD_X + FIELD_W - 30 - measureText(counter, 0.33f, 0.33f), FIELD_Y + 3, 0.6f, 0.33f, 0.33f,
		         cps > MAX_CODEPOINTS - 100 ? ScreenManager::colorError() : ScreenManager::colorTextMuted(),
		         counter);
	}
	// close button
	const float cx = FIELD_X + FIELD_W - 12, cy = FIELD_Y + 8;
	C2D_DrawLine(cx - 4, cy - 4, ScreenManager::colorTextMuted(), cx + 4, cy + 4, ScreenManager::colorTextMuted(), 1.5f,
	             0.6f);
	C2D_DrawLine(cx - 4, cy + 4, ScreenManager::colorTextMuted(), cx + 4, cy - 4, ScreenManager::colorTextMuted(), 1.5f,
	             0.6f);

	for (int i = 0; i < VISIBLE_LINES && firstLine + i < (int)lines.size(); i++) {
		const Line &l = lines[firstLine + i];
		if (l.end > l.start) {
			drawRichText(TEXT_X, TEXT_Y + i * LINE_H, 0.6f, TEXT_SCALE, TEXT_SCALE, ScreenManager::colorText(),
			             text.substr(l.start, l.end - l.start));
		}
	}
	const float caretX = TEXT_X + lineWidthTo(lines[cl], cursor);
	C2D_DrawRectSolid(caretX, TEXT_Y + (cl - firstLine) * LINE_H, 0.62f, 1.5f, LINE_H - 1,
	                  ScreenManager::colorAccent());
	if ((int)lines.size() > VISIBLE_LINES) {
		const float trackH = VISIBLE_LINES * LINE_H;
		const float thumbH = std::max(6.0f, trackH * VISIBLE_LINES / lines.size());
		const float thumbY = TEXT_Y + (trackH - thumbH) * firstLine / std::max(1, (int)lines.size() - VISIBLE_LINES);
		C2D_DrawRectSolid(FIELD_X + FIELD_W - 4, thumbY, 0.6f, 2, thumbH, ScreenManager::colorTextMuted());
	}

	// toolbar or mention suggestions
	const auto labels = toolbarLabels();
	for (int i = 0; i < (int)labels.size(); i++) {
		float x, y, w, h;
		toolbarRect(i, x, y, w, h);
		const bool focused = focusRow == 0 && focusCol == i;
		drawRoundedRect(x, y, 0.6f, w, h, 4.0f,
		                focused ? ScreenManager::colorSelection()
		                        : (suggestions.empty() ? ScreenManager::colorBackground()
		                                               : ScreenManager::colorBackgroundLight()));
		const u32 ink = focused ? ScreenManager::colorWhite() : ScreenManager::colorText();
		const std::string label = getTruncatedText(labels[i], w - 4, 0.4f, 0.4f);
		centeredLabel(x, y, w, h, 0.4f, ink, label);
		if (suggestions.empty()) {
			if (i == 2) { // strike
				C2D_DrawRectSolid(x + w / 2 - 4, y + h / 2, 0.73f, 8, 1, ink);
			} else if (i == 3) { // underline
				C2D_DrawRectSolid(x + w / 2 - 4, y + h - 5, 0.73f, 8, 1, ink);
			}
		}
	}

	// keys
	const auto r = rows();
	for (int row = 0; row < (int)r.size(); row++) {
		for (int col = 0; col < (int)r[row].size(); col++) {
			const Key &k = r[row][col];
			float x, y, w, h;
			keyRect(r, row, col, x, y, w, h);
			const bool focused = focusRow == row + 1 && focusCol == col;
			const bool pressed = heldRow == row + 1 && heldCol == col;
			const bool special = k.action != Action::INSERT && k.action != Action::SPACE;
			u32 fill = special ? ScreenManager::colorBackground() : ScreenManager::colorBackgroundLight();
			if (k.action == Action::SEND) {
				fill = ScreenManager::colorAccent();
			}
			if (k.action == Action::SHIFT && (shift || capsLock)) {
				fill = ScreenManager::colorAccent();
			}
			if (focused || pressed) {
				fill = ScreenManager::colorSelection();
			}
			drawRoundedRect(x, y, 0.65f, w, h, 5.0f, fill);
			const u32 ink = (focused || pressed || k.action == Action::SEND ||
			                 (k.action == Action::SHIFT && (shift || capsLock)))
			                    ? ScreenManager::colorWhite()
			                    : ScreenManager::colorText();
			const float mx = x + w / 2.0f, my = y + h / 2.0f;
			switch (k.action) {
			case Action::SHIFT:
				drawShiftIcon(mx, my, ink, capsLock);
				break;
			case Action::BACKSPACE:
				drawBackspaceIcon(mx, my, ink);
				break;
			case Action::NEWLINE:
				drawNewlineIcon(mx, my, ink);
				break;
			case Action::SEND:
				drawSendIcon(mx, my, ink);
				break;
			case Action::EMOJI: {
				const std::string smile = "\xF0\x9F\x98\x80";
				const float ew = measureRichText(smile, 0.5f, 0.5f);
				drawRichText(mx - ew / 2.0f, my - 8, 0.72f, 0.5f, 0.5f, ink, smile);
				break;
			}
			default:
				centeredLabel(x, y, w, h, k.label.size() > 2 ? 0.4f : 0.55f, ink, k.label);
				break;
			}
		}
	}
}

} // namespace UI
