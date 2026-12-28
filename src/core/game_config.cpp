#include "core/game_config.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>

namespace crusader {

namespace {

bool is_blank(char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; }

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

// A line as 1020:0000 reads it (FILEPARS.C): lines starting with '#' or '/'
// are comments; then blanks skipped, the key up to '=' and cut at its first
// blank, the value the first word after '=', both lowered (strlwr).
struct Entry {
    std::string key, value;
};

// @orig 1020:0000
Entry entry_of(std::string_view line) {
    if (line.empty() || line[0] == '#' || line[0] == '/') return {};
    std::size_t i = 0;
    while (i < line.size() && is_blank(line[i])) ++i;
    const auto eq = line.find('=', i);
    if (eq == std::string_view::npos) return {};
    std::size_t k = i;
    while (k < eq && !is_blank(line[k])) ++k;
    std::size_t v = eq + 1;
    while (v < line.size() && is_blank(line[v])) ++v;
    std::size_t w = v;
    while (w < line.size() && !is_blank(line[w])) ++w;
    return {lower(line.substr(i, k - i)), lower(line.substr(v, w - v))};
}

// The keys of the port's enhancements window (not "checkupdates" and the
// news, which the main menu writes, nor the controller's): a file without any
// is a fresh install's (or the original game's), which gets the port's
// recommended settings (set_fresh_install_defaults).
constexpr std::string_view kEnhancementKeys[] = {
    "followplayer", "directionalmove", "viewzoom", "smoothscaling", "lighting", "volumetricsmoke", "flashlight",
    "ceilinglights", "ambientlight", "nativeresolution", "autosave", "instantquicksave", "directionalaim", "drawonaim", "preciseaim", "advancedai", "fireonmove",
    "togglerun", "impactmarks", "bloodmarks", "goremode", "casings", "barrelleaks", "debris", "glassdebris", "scenerydebris", "lasersight", "lasercolor", "remainsloot",
    "language", "vibration", "vibrationintensity", "lightingquality", "christmas",
    "voxelsilencer", "analoguemovement", "minigun", "railgun", "framelimit", "keycarddisplay"
};

// "lightingquality": low, medium, high (GameConfig::lighting_quality).
constexpr std::string_view kLightingQualities[] = {"low", "medium", "high"};

bool is_enhancement_key(std::string_view key) {
    return std::find(std::begin(kEnhancementKeys), std::end(kEnhancementKeys), key) != std::end(kEnhancementKeys);
}

// "true", "1" or "yes" (No Regret's "bigvideo", "moviehicolor", "violence").
bool is_yes(std::string_view value) { return value == "true" || value == "1" || value == "yes"; }

// atoi, as the original reads numbers.
int number(std::string_view value) { return std::atoi(std::string(value).c_str()); }

// "viewzoom" in hundredths: 0, or 100..400 ("2", "1.5", "1,5"); anything else is clamped.
int view_zoom_pct_of(std::string_view value) {
    std::string text(value);
    std::replace(text.begin(), text.end(), ',', '.');
    const double zoom = std::atof(text.c_str());
    if (!(zoom >= 0.005)) return 0;
    return std::clamp(static_cast<int>(std::lround(zoom * 100)), 100, 400);
}

std::string view_zoom_text(int pct) {
    if (pct % 100 == 0) return std::to_string(pct / 100);
    std::string text = std::to_string(pct / 100) + '.' + (pct % 100 < 10 ? "0" : "") + std::to_string(pct % 100);
    if (text.back() == '0') text.pop_back();
    return text;
}

}  // namespace

int GameConfig::next_view_zoom(int current_pct, int limit_pct) {
    for (const int step : {100, 150, 200, 300, 400}) {
        if (step > current_pct && (step <= limit_pct || step == 100)) return step;
    }
    return 0;
}

// @orig 1020:0000
GameConfig GameConfig::load(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return parse({});
    std::ostringstream s;
    s << in.rdbuf();
    return parse(s.str());
}

// @orig 1020:0000
// No Regret reads "violence" and "lowresmovies", takes "true", "1" or "yes"
// for "bigvideo", and no longer reads "noweasel", "videosize" or
// "fullinstall" ("cdicon" is recognised and ignored).
GameConfig GameConfig::parse(std::string_view text) {
    GameConfig c;
    bool enhancements = false;  // a key of the enhancements window
    // The two options "debris" gathers, in a file written before it.
    std::optional<bool> glass_debris, scenery_debris, debris;
    bool news_key = false;
    while (!text.empty()) {
        const auto end = text.find_first_of("\r\n");
        const std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (line.empty()) continue;
        c.lines_.emplace_back(line);
        const Entry e = entry_of(line);
        const std::string_view key = e.key;
        const std::string_view value = e.value;
        enhancements = enhancements || is_enhancement_key(key);
        if (key == "soundvolume") c.sound_volume = number(value);
        else if (key == "musicvolume") c.music_volume = number(value);
        else if (key == "filter") c.filter = value == "true";
        else if (key == "dma") c.dma = number(value);
        else if (key == "animation") c.animation = number(value);
        else if (key == "frameskip") c.frameskip = number(value);
        else if (key == "limitblasts") c.limit_blasts = value == "true";
        else if (key == "mousespeed") c.mouse_speed = number(value);
        else if (key == "bigvideo") c.big_video = is_yes(value);
        else if (key == "lowresmovies") c.low_res_movies = value == "true";
        else if (key == "moviehicolor") c.movie_hicolor = is_yes(value);
        else if (key == "violence") c.violence = is_yes(value);
        else if (key == "subtitles") c.subtitles = value == "true";
        else if (key == "followplayer") c.follow_player = value == "true";
        else if (key == "directionalmove") c.directional_move = value == "true";
        else if (key == "viewzoom") c.view_zoom_pct = view_zoom_pct_of(value);
        else if (key == "smoothscaling") c.smooth_scaling = value == "true";
        else if (key == "framelimit") c.frame_limit = number(value) >= 30 ? std::min(number(value), 1000) : 0;
        else if (key == "lighting") c.lighting = value == "true";
        else if (key == "lightingquality") {
            for (int q = 0; q < 3; ++q)
                if (value == kLightingQualities[q]) c.lighting_quality = q;
        }
        else if (key == "volumetricsmoke") c.volumetric_smoke = value != "false";
        else if (key == "flashlight") c.flashlight = value != "false";
        else if (key == "ceilinglights") c.ceiling_lights = value != "false";
        else if (key == "ambientlight") c.ambient_light = std::clamp(number(value), 0, 100);
        else if (key == "nativeresolution") c.native_resolution = value != "false";
        else if (key == "autosave") c.autosave = value != "false";
        else if (key == "directionalaim") c.directional_aim = value == "true";
        else if (key == "drawonaim") c.draw_on_aim = value != "false";
        else if (key == "preciseaim") c.precise_aim = value == "true";
        else if (key == "advancedai") c.advanced_ai = value == "true";
        else if (key == "fireonmove") c.fire_on_move = value == "true";
        else if (key == "keycarddisplay") c.keycard_display = value == "true";
        else if (key == "instantquicksave") c.instant_quick_save = value == "true";
        else if (key == "togglerun") c.toggle_run = value == "true";
        else if (key == "impactmarks") c.impact_marks = value == "true";
        else if (key == "bloodmarks") c.blood_marks = value == "true";
        else if (key == "christmas") c.christmas = value != "false";
        else if (key == "minigun") c.minigun = value != "false";
        else if (key == "railgun") c.railgun = value != "false";
        else if (key == "checkupdates") c.check_updates = value == "false" ? 0 : value == "true" ? 1 : -1;
        else if (key == "checknews") {
            c.check_news = value == "false" ? 0 : value == "true" ? 1 : -1;
            news_key = true;
        }
        else if (key == "newsread") c.news_read = std::max<long long>(std::atoll(std::string(value).c_str()), 0);
        else if (key == "newsseen") {
            std::size_t pos = 0;
            while (pos < value.size()) {
                std::size_t end = value.find(',', pos);
                if (end == std::string_view::npos) end = value.size();
                const std::string id(value.substr(pos, end - pos));
                if (!id.empty()) c.news_seen.push_back(static_cast<std::uint32_t>(std::strtoul(id.c_str(), nullptr, 16)));
                pos = end + 1;
            }
        }
        else if (key == "goremode") c.gore_mode = value == "true";
        else if (key == "casings") c.casings = value == "true";
        else if (key == "barrelleaks") c.barrel_leaks = value == "true";
        else if (key == "debris") debris = value == "true";
        else if (key == "glassdebris") glass_debris = value == "true";
        else if (key == "scenerydebris") scenery_debris = value == "true";
        else if (key == "lasersight") c.laser_sight = value == "true";
        else if (key == "lasercolor") c.laser_colour = value == "green" ? 1 : value == "blue" ? 2 : 0;
        else if (key == "remainsloot") c.remains_loot = value == "true";
        else if (key == "language") c.language = value;
        else if (key == "voxelsilencer") c.voxel_silencer = value == "true";
        else if (key == "analoguemovement") c.analogue_movement = value == "true";
        else if (key == "fullscreen") c.fullscreen = value == "true";
        else if (key == "vibration") c.vibration = value != "false";
        else if (key == "vibrationintensity") c.vibration_intensity = std::clamp(number(value), 0, 100);
        else if (key == "padaim") c.pad.aim = std::clamp(number(value), 1, PadSettings::kAimLevels);
        else if (key == "paddeadzone") c.pad.dead_zone = std::clamp(number(value), 0, PadSettings::kDeadZoneLevels - 1);
        else if (key == "keymap") {
            std::string_view rest = value;
            for (int& in : c.keys.inputs) {
                if (rest.empty()) break;
                const auto comma = rest.find(',');
                const int input = number(rest.substr(0, comma));
                in = is_key_input(input) || is_mouse_input(input) ? input : kInputNone;
                rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
            }
        }
        else if (key == "padmap") {
            std::string_view rest = value;
            for (int& b : c.pad.buttons) {
                if (rest.empty()) break;
                const auto comma = rest.find(',');
                b = std::clamp(number(rest.substr(0, comma)), kPadDefaultRole, static_cast<int>(kPadActionCount) - 1);
                rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
            }
        }
    }
    c.debris = debris ? *debris : glass_debris.value_or(false) || scenery_debris.value_or(false);
    // Before "checknews", "checkupdates" answered for the news too.
    if (!news_key) c.check_news = c.check_updates;
    if (!enhancements) {
        c.set_fresh_install_defaults();
        c.fresh_install_ = true;
    }
    return c;
}

// @orig none: port addition, the settings the port's author plays with
// (the enhancements window's), for a file that has none of its keys.
void GameConfig::set_fresh_install_defaults() {
    follow_player = true;
    directional_move = true;
    directional_aim = true;
    smooth_scaling = true;
    toggle_run = true;
    impact_marks = true;
    blood_marks = true;
    casings = true;
    barrel_leaks = true;
    debris = true;
    lighting = true;
    remains_loot = true;
    gore_mode = true;
    view_zoom_pct = 200;
}

// @orig none: port addition (F12, the original game)
GameConfig GameConfig::without_enhancements() const {
    GameConfig out = *this;
    out.voxel_silencer = out.analogue_movement = false;
    out.follow_player = false;
    out.directional_move = out.directional_aim = out.draw_on_aim = out.precise_aim = false;
    out.instant_quick_save = false;
    out.advanced_ai = out.fire_on_move = false;
    out.keycard_display = false;
    out.toggle_run = false;
    out.native_resolution = false;
    out.view_zoom_pct = 0;
    out.smooth_scaling = false;
    out.autosave = false;
    out.impact_marks = out.blood_marks = out.gore_mode = out.casings = false;
    out.barrel_leaks = out.debris = false;
    out.laser_sight = false;
    out.remains_loot = false;
    out.lighting = false;
    out.christmas = false;
    out.minigun = out.railgun = false;
    return out;
}

// @orig 1020:0DB7
// No Regret writes "fullinstall", "lowresmovies" and "violence", and no
// longer "noweasel".
std::string GameConfig::text() const {
    GameConfig out = *this;
    out.set("musicvolume", std::to_string(music_volume));
    out.set("soundvolume", std::to_string(sound_volume));
    out.set("mousespeed", std::to_string(mouse_speed));
    out.set("animation", std::to_string(animation));
    out.set("limitblasts", limit_blasts ? "true" : "false");
    out.set("frameskip", std::to_string(frameskip));
    out.set("filter", filter ? "true" : "false");
    // DS:1184, never cleared: always written.
    out.set("fullinstall", "true");
    // Written only when set (DS:030A != 0).
    if (subtitles) out.set("subtitles", "true");
    else out.erase("subtitles");
    out.set("lowresmovies", low_res_movies ? "true" : "false");
    // Written only when set (DS:75A2 != 0).
    if (big_video) out.set("bigvideo", "true");
    else out.erase("bigvideo");
    out.set("moviehicolor", movie_hicolor ? "true" : "false");
    // The original rewrites the file, so a No Remorse "noweasel" goes.
    out.erase("noweasel");
    out.set("followplayer", follow_player ? "true" : "false");
    out.set("directionalmove", directional_move ? "true" : "false");
    out.set("viewzoom", view_zoom_text(view_zoom_pct));
    out.set("smoothscaling", smooth_scaling ? "true" : "false");
    if (frame_limit) out.set("framelimit", std::to_string(frame_limit));
    else out.erase("framelimit");
    if (!native_resolution) out.set("nativeresolution", "false");
    else out.erase("nativeresolution");
    if (!autosave) out.set("autosave", "false");
    else out.erase("autosave");
    out.set("directionalaim", directional_aim ? "true" : "false");
    if (!draw_on_aim) out.set("drawonaim", "false");
    else out.erase("drawonaim");
    if (precise_aim) out.set("preciseaim", "true");
    else out.erase("preciseaim");
    if (advanced_ai) out.set("advancedai", "true");
    else out.erase("advancedai");
    if (fire_on_move) out.set("fireonmove", "true");
    else out.erase("fireonmove");
    if (keycard_display) out.set("keycarddisplay", "true");
    else out.erase("keycarddisplay");
    if (instant_quick_save) out.set("instantquicksave", "true");
    else out.erase("instantquicksave");
    out.set("togglerun", toggle_run ? "true" : "false");
    out.set("impactmarks", impact_marks ? "true" : "false");
    out.set("bloodmarks", blood_marks ? "true" : "false");
    out.set("goremode", gore_mode ? "true" : "false");
    out.set("casings", casings ? "true" : "false");
    out.set("barrelleaks", barrel_leaks ? "true" : "false");
    out.set("debris", debris ? "true" : "false");
    out.erase("glassdebris");
    out.erase("scenerydebris");
    if (laser_sight) out.set("lasersight", "true");
    else out.erase("lasersight");
    // "lasercolor" (port addition): red by default, written only when another
    // colour is picked.
    if (laser_colour == 1) out.set("lasercolor", "green");
    else if (laser_colour == 2) out.set("lasercolor", "blue");
    else out.erase("lasercolor");
    out.set("lighting", lighting ? "true" : "false");
    if (lighting_quality != 1) out.set("lightingquality", std::string(kLightingQualities[std::clamp(lighting_quality, 0, 2)]));
    else out.erase("lightingquality");
    if (!volumetric_smoke) out.set("volumetricsmoke", "false");
    else out.erase("volumetricsmoke");
    if (check_updates >= 0) out.set("checkupdates", check_updates ? "true" : "false");
    else out.erase("checkupdates");
    if (check_news >= 0) out.set("checknews", check_news ? "true" : "false");
    else out.erase("checknews");
    if (!christmas) out.set("christmas", "false");
    else out.erase("christmas");
    if (!minigun) out.set("minigun", "false");
    else out.erase("minigun");
    if (!railgun) out.set("railgun", "false");
    else out.erase("railgun");
    if (news_read > 0) out.set("newsread", std::to_string(news_read));
    else out.erase("newsread");
    if (!news_seen.empty()) {
        std::string ids;
        char hex[16];
        for (const std::uint32_t id : news_seen) {
            std::snprintf(hex, sizeof hex, "%08x", static_cast<unsigned>(id));
            if (!ids.empty()) ids += ',';
            ids += hex;
        }
        out.set("newsseen", ids);
    } else {
        out.erase("newsseen");
    }
    if (!flashlight) out.set("flashlight", "false");
    else out.erase("flashlight");
    if (!ceiling_lights) out.set("ceilinglights", "false");
    else out.erase("ceilinglights");
    if (ambient_light != 85) out.set("ambientlight", std::to_string(ambient_light));
    else out.erase("ambientlight");
    out.set("remainsloot", remains_loot ? "true" : "false");
    if (!language.empty()) out.set("language", language);
    else out.erase("language");
    if (voxel_silencer) out.set("voxelsilencer", "true");
    else out.erase("voxelsilencer");
    if (analogue_movement) out.set("analoguemovement", "true");
    else out.erase("analoguemovement");
    if (fullscreen) out.set("fullscreen", "true");
    else out.erase("fullscreen");
    if (!vibration) out.set("vibration", "false");
    else out.erase("vibration");
    if (vibration_intensity != 100) out.set("vibrationintensity", std::to_string(vibration_intensity));
    else out.erase("vibrationintensity");
    // The controller settings: only when they differ from the defaults.
    // ("padbuttons" was an earlier format, dropped.)
    out.erase("padbuttons");
    if (pad.is_default()) {
        out.erase("padmap");
        out.erase("padaim");
        out.erase("paddeadzone");
    } else {
        std::string buttons;
        for (const int b : pad.buttons) buttons += (buttons.empty() ? "" : ",") + std::to_string(b);
        out.set("padmap", buttons);
        out.set("padaim", std::to_string(pad.aim));
        out.set("paddeadzone", std::to_string(pad.dead_zone));
    }
    // Character 9 of "VIOLENCE=1" (DS:0AE1).
    out.set("violence", violence ? "true" : "false");
    // The keyboard and mouse bindings, likewise.
    if (keys.is_default()) {
        out.erase("keymap");
    } else {
        std::string inputs;
        for (const int in : keys.inputs) inputs += (inputs.empty() ? "" : ",") + std::to_string(in);
        out.set("keymap", inputs);
    }
    std::string s;
    for (const std::string& line : out.lines_) s += line + "\r\n";
    return s;
}

// @orig 1020:0DB7
void GameConfig::save(const std::filesystem::path& path) const {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    const std::string s = text();
    out.write(s.data(), static_cast<std::streamsize>(s.size()));
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

// @orig none: the original sets its globals directly
void GameConfig::set(std::string_view key, const std::string& value) {
    const std::string line = std::string(key) + "=" + value;
    for (std::string& l : lines_) {
        if (entry_of(l).key == key) {
            l = line;
            return;
        }
    }
    lines_.push_back(line);
}

void GameConfig::erase(std::string_view key) {
    std::erase_if(lines_, [key](const std::string& l) { return entry_of(l).key == key; });
}

// @orig 1020:0000
bool GameConfig::has(std::string_view key) const {
    return std::any_of(lines_.begin(), lines_.end(), [key](const std::string& l) { return entry_of(l).key == key; });
}

}  // namespace crusader
