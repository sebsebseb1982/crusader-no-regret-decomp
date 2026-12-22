#include "engine/ui/shape_dialog.hpp"

#include "core/language.hpp"
#include "engine/ui/gump_keys.hpp"

#include <algorithm>

namespace crusader {

namespace {

constexpr std::uint16_t kYesShape = 0x13, kNoShape = 0x14, kOkShape = 0x50;
constexpr int kOkX = 91, kButtonY = 47;

// The caption: the shapes' background, and the face and the rounded edges of
// their letters (GAMEPAL.PAL); font 14 has its face in 13. The first line of
// two is at y 8, one line at 18, as in the French and the US shapes.
constexpr std::uint8_t kDialogBlack = 31, kLetterFace = 68, kLetterEdge = 69, kFontFace = 13, kFontEdge = 253;
constexpr int kCaptionY = 8, kCaptionStep = 15, kSingleCaptionY = 18, kFrameWidth = 3;

// No Regret's: white letters with a pink edge (font 14 has them in 254 and 41)
// on a screen of the reds 240 and 242..246, any other colour there being a letter's;
// (kScreenX0, kScreenY0)-(kScreenX1, kScreenY1) is inside its dashed line and
// above the buttons. The lines are centred on the height of the English words.
constexpr std::uint8_t kRegretFace = 16, kRegretEdge = 228, kRegretFontFace = 254, kRegretFontEdge = 41;
constexpr int kScreenX0 = 26, kScreenY0 = 28, kScreenX1 = 144, kScreenY1 = 76;
constexpr int kRegretCaptionMiddle = 49, kRegretCaptionStep = 14, kCapitalHeight = 10;

bool screen_red(std::uint8_t colour) { return colour == 240 || (colour >= 242 && colour <= 246); }

struct YesNo {
    int yes_x, no_x, y;
};

// World_on_key gives the places: in the French executable the quit question
// has its own (13E8:159A), the quick load and save ones share theirs
// (13E8:1ACD, 1BAB); the US one uses the same for the three, and No Regret
// (1008:1565) its own for the three, lower; the German No Regret moves "no"
// left for its German pictures.
YesNo yes_no_places(std::uint16_t shape) {
    if (regret_data()) return {44, german_version() ? 85 : 99, 78};
    if (us_version()) return {55, 135, kButtonY};
    if (shape == ShapeDialog::kQuitQuestion) return {57, 125, kButtonY};
    return {49, 121, kButtonY};
}

const ShapeFrame* first_frame(ShapeCache& gumps, std::uint16_t shape, std::size_t frame = 0) {
    const Shape* s = gumps.get(shape);
    return s && frame < s->frames().size() ? &s->frames()[frame] : nullptr;
}

}  // namespace

// @orig 1370:0000
ShapeButton::ShapeButton(ShapeCache& g, std::uint16_t s, int i, int x, int y) : gumps(&g), shape(s), id(i) {
    const ShapeFrame* f = first_frame(g, s);
    const int w = f ? f->width : 1;
    const int h = f ? f->height : 1;
    rect = {x, y, x + w - 1, y + h - 1};
}

// @orig 1370:0105
// No Regret takes the whole rectangle; No Remorse (1378:0105) only the shape's
// pixels in it.
bool ShapeButton::contains(int x, int y) const {
    if (!rect.contains(x, y)) return false;
    if (regret_data()) return true;
    const ShapeFrame* f = first_frame(*gumps, shape, selected ? 1 : 0);
    return f && f->pixel(x - rect.x0, y - rect.y0) >= 0;
}

void ShapeButton::draw(Surface8& screen) const {
    if (const ShapeFrame* f = first_frame(*gumps, shape, selected ? 1 : 0)) f->draw(screen, rect.x0, rect.y0);
}

// @orig 1308:001D
void ShapeButtons::mouse_down(int x, int y) {
    if (captured_ >= 0) return;
    for (std::size_t i = 0; i < buttons.size(); ++i) {
        if (buttons[i].contains(x, y)) {
            captured_ = static_cast<int>(i);
            buttons[i].selected = true;
            return;
        }
    }
}

void ShapeButtons::mouse_move(int x, int y) {
    if (captured_ < 0) return;
    ShapeButton& b = buttons[captured_];
    b.selected = b.contains(x, y);
}

// @orig 1308:001D
int ShapeButtons::mouse_up(int x, int y) {
    // 1310:001D: the capture ends; the button is not deselected.
    if (captured_ < 0) return -1;
    const ShapeButton& b = buttons[captured_];
    captured_ = -1;
    return b.contains(x, y) ? b.id : -1;
}

void ShapeButtons::draw(Surface8& screen) const {
    for (const ShapeButton& b : buttons) b.draw(screen);
}

// @orig 13D8:0000 13D8:0383
ShapeDialog::ShapeDialog(ShapeCache& gumps, std::uint16_t shape, bool question)
    : gumps_(&gumps), shape_(shape), question_(question) {
    const ShapeFrame* f = first_frame(gumps, shape);
    const int w = f ? f->width : 1;
    const int h = f ? f->height : 1;
    const int x = (640 - w) >> 1;
    const int y = (479 - h) >> 1;
    rect_ = {x, y, x + w - 1, y + h - 1};
    if (question) {
        const YesNo p = yes_no_places(shape);
        buttons_.buttons.emplace_back(gumps, kYesShape, 1, x + p.yes_x, y + p.y);
        buttons_.buttons.emplace_back(gumps, kNoShape, 0, x + p.no_x, y + p.y);
    } else if (regret_data()) {
        // No Regret (1008:1565); the German one at (63, 78).
        if (german_version()) buttons_.buttons.emplace_back(gumps, kOkShape, 1, x + 63, y + 78);
        else buttons_.buttons.emplace_back(gumps, kOkShape, 1, x + 74, y + 64);
    } else {
        buttons_.buttons.emplace_back(gumps, kOkShape, 1, x + kOkX, y + kButtonY);
    }
}

ShapeDialog ShapeDialog::question(ShapeCache& gumps, std::uint16_t shape) { return {gumps, shape, true}; }

ShapeDialog ShapeDialog::notice(ShapeCache& gumps, std::uint16_t shape) { return {gumps, shape, false}; }

void ShapeDialog::draw(Surface8& screen) const {
    if (const ShapeFrame* f = first_frame(*gumps_, shape_)) f->draw(screen, rect_.x0, rect_.y0);
    if (!caption_.empty()) draw_caption(screen);
    buttons_.draw(screen);
}

// @orig none: the port's text in a question
int ShapeDialog::caption_width() { return regret_data() ? 124 : 200; }

// @orig none: the port's text in a question
int ShapeDialog::caption_lines() { return regret_data() ? 3 : 2; }

// @orig none: the port's text in a question
void ShapeDialog::set_caption(const FontSet& fonts, const std::string& text) {
    fonts_ = &fonts;
    caption_.clear();
    std::string words = text;
    if (regret_data() && !words.empty() && words.back() == '?') words.pop_back();
    const TextWriter writer(fonts, kCaptionFont);
    for (std::size_t at = 0; at < words.size();) {
        const std::size_t end = std::min(words.find(' ', at), words.size());
        const std::string word = words.substr(at, end - at);
        at = end + 1;
        if (word.empty()) continue;
        if (!caption_.empty() && writer.measure(caption_.back() + ' ' + word).width <= caption_width()) {
            caption_.back() += ' ' + word;
        } else {
            caption_.push_back(word);
        }
    }
}

// Paints out No Regret's words: a pixel of a letter, or beside one, takes the
// colour of the nearest plain one of its row or column, in turn when several
// are as near, which keeps the shading's dither.
// @orig none: the port's text in a question
void ShapeDialog::erase_words(Surface8& screen) const {
    const ShapeFrame* f = first_frame(*gumps_, shape_);
    if (!f || f->width <= kScreenX1 || f->height <= kScreenY1) return;
    Surface8 picture(f->width, f->height);
    f->draw(picture, 0, 0);
    const auto plain = [&](int x, int y) {
        if (x <= kScreenX0 || x >= kScreenX1 || y <= kScreenY0 || y >= kScreenY1) return false;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (!screen_red(picture.row(y + dy)[x + dx])) return false;
            }
        }
        return true;
    };
    for (int y = kScreenY0 + 1; y < kScreenY1; ++y) {
        const int sy = rect_.y0 + y;
        if (sy < 0 || sy >= screen.height) continue;
        for (int x = kScreenX0 + 1; x < kScreenX1; ++x) {
            const int sx = rect_.x0 + x;
            if (sx < 0 || sx >= screen.width || plain(x, y)) continue;
            for (int d = 1; d < kScreenX1 - kScreenX0; ++d) {
                const int around[4][2] = {{x, y - d}, {x, y + d}, {x - d, y}, {x + d, y}};
                std::uint8_t colours[4];
                int count = 0;
                for (const auto& p : around) {
                    if (plain(p[0], p[1])) colours[count++] = picture.row(p[1])[p[0]];
                }
                if (count == 0) continue;
                screen.row(sy)[sx] = colours[(x + y) % count];
                break;
            }
        }
    }
}

// @orig none: the port's text in a question
void ShapeDialog::draw_caption(Surface8& screen) const {
    const auto plot = [&](int x, int y, std::uint8_t colour) {
        if (x >= 0 && y >= 0 && x < screen.width && y < screen.height) screen.row(y)[x] = colour;
    };
    const bool regret = regret_data();
    if (regret) {
        erase_words(screen);
    } else {
        for (int y = rect_.y0 + kFrameWidth; y < rect_.y0 + kButtonY; ++y) {
            for (int x = rect_.x0 + kFrameWidth; x <= rect_.x1 - kFrameWidth; ++x) plot(x, y, kDialogBlack);
        }
    }
    const std::uint8_t font_face = regret ? kRegretFontFace : kFontFace, font_edge = regret ? kRegretFontEdge : kFontEdge;
    const std::uint8_t face = regret ? kRegretFace : kLetterFace, edge = regret ? kRegretEdge : kLetterEdge;
    const int step = regret ? kRegretCaptionStep : kCaptionStep;
    const int lines = static_cast<int>(caption_.size());
    // The middle of the text's column (No Regret's screen is left of the shape's).
    const int middle = regret ? 2 * rect_.x0 + kScreenX0 + kScreenX1 + 1 : rect_.x0 + rect_.x1 + 1;
    const TextWriter writer(*fonts_, kCaptionFont);
    int y = rect_.y0 + (lines == 1 ? kSingleCaptionY : kCaptionY);
    if (regret) y = rect_.y0 + kRegretCaptionMiddle - (step * (lines - 1) + kCapitalHeight) / 2;
    for (const std::string& line : caption_) {
        int x = (middle - writer.measure(line).width) / 2;
        for (const char c : line) {
            const auto code = static_cast<unsigned char>(c);
            if (const ShapeFrame* g = fonts_->glyph(kCaptionFont, code)) {
                // From the top of a line of capitals to that of this glyph.
                const int top = y + writer.baseline() - g->yoff;
                for (int gy = 0; gy < g->height; ++gy) {
                    for (int gx = 0; gx < g->width; ++gx) {
                        const int colour = g->pixel(gx, gy);
                        if (colour == font_face) plot(x + gx, top + gy, face);
                        else if (colour == font_edge) plot(x + gx, top + gy, edge);
                    }
                }
            }
            x += writer.char_width(code);
        }
        y += step;
    }
}

// @orig 13D8:0299 13D8:0575
void ShapeDialog::key(std::uint16_t code) {
    if (closed_) return;
    if (question_) {
        switch (code) {
        case 'y': case 'Y': case 'j': case 'J': case 'o': case 'O':
            close(1);
            break;
        case 'n': case 'N': case 's': case 'S': case gump_key::kEscape:
            close(0);
            break;
        default:
            break;  // not given to the dialog
        }
    } else if (code == gump_key::kEnter || code == gump_key::kEscape) {
        close(0);
    }
}

void ShapeDialog::mouse_up(int x, int y) {
    if (closed_) return;
    const int id = buttons_.mouse_up(x, y);
    if (id >= 0) close(id);
}

void ShapeDialog::close(int result) {
    closed_ = true;
    result_ = result;
}

}  // namespace crusader
