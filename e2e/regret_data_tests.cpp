// Checks on the No Regret data (English 1.06, data/, not in the repository):
// the readers of its files and the start of a new game. Each check states a
// fact of that data; a fact that differs from No Remorse says so.
// Usage: regret_data_tests <data_dir> [--png DIR]

#include "core/anim_dat.hpp"
#include "core/data_info.hpp"
#include "core/dtable.hpp"
#include "core/flex.hpp"
#include "core/font.hpp"
#include "core/language.hpp"
#include "core/news.hpp"
#include "core/palette.hpp"
#include "core/png_writer.hpp"
#include "core/shape.hpp"
#include "core/typeflags.hpp"
#include "core/xform.hpp"
#include "editor/item_semantics.hpp"
#include "editor/level.hpp"
#include "editor/level_tools.hpp"
#include "editor/project.hpp"
#include "engine/audio/audio.hpp"
#include "core/pad_config.hpp"
#include "engine/ui/enhancements_screen.hpp"
#include "engine/ui/gamepad_screen.hpp"
#include "engine/ui/gump_keys.hpp"
#include "engine/ui/help_screen.hpp"
#include "engine/ui/keypad_gump.hpp"
#include "engine/ui/load_screen.hpp"
#include "engine/ui/news_screen.hpp"
#include "engine/usecode/intrinsic_numbering.hpp"
#include "engine/usecode/usecode_file.hpp"
#include "engine/usecode/world_intrinsics.hpp"
#include "engine/world/actor_anim.hpp"
#include "engine/world/activity.hpp"
#include "engine/world/attack.hpp"
#include "engine/world/collision.hpp"
#include "engine/world/enemy_moves.hpp"
#include "engine/world/hunt.hpp"
#include "engine/world/inventory.hpp"
#include "engine/world/item_selection.hpp"
#include "engine/world/ceiling_lights.hpp"
#include "engine/world/christmas_trees.hpp"
#include "engine/world/lighting.hpp"
#include "engine/world/minigun.hpp"
#include "engine/world/railgun.hpp"
#include "engine/world/render.hpp"
#include "engine/world/scenery_debris.hpp"
#include "engine/world/projectile.hpp"
#include "game/game.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace crusader;

namespace {

int failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                \
        }                                                              \
    } while (0)

constexpr std::uint32_t kFrameUs = 1'000'000 / 60;

std::filesystem::path g_png_dir;

void shot(Game& game, const char* name) {
    if (g_png_dir.empty()) return;
    Surface8 screen(Game::kScreenWidth, Game::kScreenHeight);
    game.render(screen);
    write_png(g_png_dir / name, screen, game.palette());
}

// The picture as the window shows it, in true colour, the beams drawn over.
void shot_shown(Game& game, const char* name) {
    if (g_png_dir.empty()) return;
    Surface8 screen(Game::kScreenWidth, Game::kScreenHeight);
    game.render(screen);
    std::vector<std::uint32_t> argb;
    const bool lit = game.render_lit(screen, argb);
    if (!game.frame_overlays(screen, lit).draw(argb, lit)) {
        write_png(g_png_dir / name, screen, game.palette());
        return;
    }
    std::vector<std::uint8_t> rgb;
    for (const std::uint32_t c : argb)
        for (const int shift : {16, 8, 0}) rgb.push_back(static_cast<std::uint8_t>(c >> shift));
    write_png_rgb(g_png_dir / name, screen.width, screen.height, rgb.data());
}

void shot_surface(const Surface8& screen, const Palette& palette, const char* name) {
    if (!g_png_dir.empty()) write_png(g_png_dir / name, screen, palette);
}

// The game writes nothing in the data folder: the tests only start new games.
std::filesystem::path saves_dir() {
    const auto dir = std::filesystem::temp_directory_path() / "regret_tests";
    std::filesystem::create_directories(dir);
    return dir;
}

void test_detection(const std::filesystem::path& data) {
    const DataInfo info = detect_data_info(data);
    CHECK(info.regret && info.version == "1.06" && info.us() && !info.v101());
    // Without REGRET.EXE: told by the size of UNKCOFF.DAT, version unknown.
    const auto bare = std::filesystem::temp_directory_path() / "regret_no_exe";
    std::filesystem::create_directories(bare / "USECODE");
    std::filesystem::copy_file(data / "USECODE/UNKCOFF.DAT", bare / "USECODE/UNKCOFF.DAT",
                               std::filesystem::copy_options::overwrite_existing);
    const DataInfo bare_info = detect_data_info(bare);
    CHECK(bare_info.regret && bare_info.version.empty());

    // One number of the engine per entry of UNKCOFF.DAT (350 far pointers):
    // a French No Remorse number (below 309), or 0x400 + a No Regret number
    // for the 14 entries whose routine has no French number.
    const auto numbering = regret_intrinsic_numbering();
    CHECK(std::filesystem::file_size(data / "USECODE/UNKCOFF.DAT") == 4 * numbering.size());
    CHECK(intrinsic_numbering(info).data() == numbering.data());
    int own = 0;
    for (const std::uint16_t n : numbering) {
        CHECK(n < 309 || (n >= 0x400 && n < 0x400 + numbering.size()));
        own += n >= 0x400;
    }
    CHECK(own == 14);
    // Item::I_getFrame keeps its number; the timer tick moved from 0x0B4 to 0x14B.
    CHECK(numbering[0x001] == 0x001);
    CHECK(numbering[0x14B] == 0x0B4);
}

// Every frame of every shape decodes. SHAPES.FLX has two frames of garbage
// (shape 1122, frames 23 and 24: 33 bytes each, no valid header), which the
// reader turns into empty frames; No Remorse has none.
void test_shapes(const std::filesystem::path& data) {
    struct Archive {
        const char* file;
        ShapeLayout layout;
    };
    for (const Archive& a : {Archive{"STATIC/SHAPES.FLX", ShapeLayout::World}, Archive{"STATIC/GUMPS.FLX", ShapeLayout::Flat2D}}) {
        const auto flex = FlexArchive::open(data / a.file);
        std::size_t shapes = 0, frames = 0, errors = 0;
        std::set<std::pair<std::size_t, std::size_t>> bad;
        for (std::size_t i = 0; i < flex.count(); ++i) {
            const auto entry = flex.entry(i);
            if (entry.empty()) continue;
            try {
                const auto shape = Shape::parse(entry, a.layout, true);
                for (std::size_t k = 0; k < shape.frames().size(); ++k) {
                    const auto& f = shape.frames()[k];
                    Surface8 s(f.width + 2, f.height + 2);
                    f.draw(s, f.xoff + 1, f.yoff + 1);
                    f.draw(s, f.xoff + 1, f.yoff + 1, true);
                    ++frames;
                }
                if (shape.bad_frames() != 0) {
                    const auto strict = [&](std::size_t k) {
                        return shape.frames()[k].width == 0 && shape.frames()[k].height == 0 && shape.frames()[k].lines.empty();
                    };
                    for (std::size_t k = 0; k < shape.frames().size(); ++k) {
                        if (strict(k)) bad.insert({i, k});
                    }
                }
                ++shapes;
            } catch (const std::exception& e) {
                if (errors++ < 5) std::fprintf(stderr, "  %s #%zu: %s\n", a.file, i, e.what());
            }
        }
        std::printf("%s: %zu shapes, %zu frames, %zu errors, %zu unreadable frames\n", a.file, shapes, frames, errors, bad.size());
        CHECK(errors == 0);
        if (a.layout == ShapeLayout::World) {
            CHECK(shapes == 1641 && frames == 35578);
            const std::set<std::pair<std::size_t, std::size_t>> expected = {{1122, 23}, {1122, 24}};
            CHECK(bad == expected);
        } else {
            CHECK(shapes == 101 && frames == 294 && bad.empty());
        }
    }
    // Fonts: two more than No Remorse (8 and 18); font 2 has the same 128
    // frames stored with an end offset instead of a length.
    const auto fonts = FontSet::load(data / "STATIC/FONTS.FLX");
    CHECK(fonts.bad_frames() == 128);
    CHECK(fonts.glyph(8, 'A') && fonts.glyph(18, 'A'));
}

void test_tables(const std::filesystem::path& data) {
    const auto types = load_typeflags(data / "STATIC/TYPEFLAG.DAT");
    CHECK(types.size() == 2048);
    const auto anims = AnimDat::load(data / "STATIC/ANIM.DAT");
    std::size_t animated = 0;
    for (std::uint16_t s = 0; s < AnimDat::kShapes; ++s) animated += anims.has_shape(s);
    std::printf("ANIM.DAT: %zu animated shapes, %zu actions\n", animated, anims.action_count());
    // No Remorse: 41 animated shapes, 357 actions.
    CHECK(animated == 60 && anims.action_count() == 476);
}

// A new game: the first map loads, the scripts run without fault and every
// intrinsic they call is bound.
void test_new_game(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    CHECK(game.data_version() == "1.06");
    // The tables of REGRET.EXE: the new weapons, their ammunition and fire types.
    CHECK(std::string(dtable::weapon_name(0x5F6)) == "BK-16" && std::string(dtable::weapon_name(0x198)) == "XP-5");
    CHECK(dtable::ammo_shape(0x5F6) == 1557 && dtable::clip_size(0x5F6) == 12);
    CHECK(std::string(dtable::item_name(1261)) == "VIR IMAGER" && dtable::item_icon(1261) == 32);
    CHECK(dtable::fire_type(0x16) != nullptr && dtable::fire_type(0x17) == nullptr);
    CHECK(dtable::fire_type(5)->min_damage() == 45 && dtable::fire_type(5)->max_damage() == 60);
    CHECK(game.world().equip_slots() == 45);
    game.new_game(0);
    World& w = game.world();
    game.update(kFrameUs);
    const Item* player = w.get(1);
    std::printf("new game: map %d, player at (%d, %d, %d), movie %d\n", w.current_map(), player ? player->x : -1,
                player ? player->y : -1, player ? player->z : -1, game.movie() ? 1 : 0);
    CHECK(player != nullptr);
    if (game.movie()) {
        game.key(0x01, false, true, 0, 0x1B);
        for (int i = 0; game.movie() && i < 200; ++i) game.update(kFrameUs);
        game.key(0x01, false, false, 0);
    }
    for (int i = 0; i < 1800; ++i) game.update(kFrameUs);
    shot(game, "new_game.png");
    player = w.get(1);
    std::printf("after 30 s: map %d, player at (%d, %d, %d)\n", w.current_map(), player->x, player->y, player->z);
    // The mission's music: the track of map 1 ("ninth"), asked as track 0x45.
    if (Audio* audio = w.audio()) {
        std::printf("music: track %d\n", audio->music.current());
        CHECK(audio->music.current() == Music::map_track(w.current_map()) && Music::map_track(1) == 1);
        CHECK(audio->music.file_name(1) == std::optional<std::string>("ninth"));
    }
    // The No Regret only intrinsic not written yet: the Xan movie (0x06D).
    const std::set<std::uint16_t> todo = {0x46D};
    bool unknown_unbound = false;
    for (const auto& [number, calls] : game.machine().unbound_intrinsic_calls()) {
        if (todo.count(number)) continue;
        std::fprintf(stderr, "unbound intrinsic 0x%03X: %u calls\n", number, calls);
        unknown_unbound = true;
    }
    for (const auto& f : game.machine().faults()) std::fprintf(stderr, "fault: %s\n", f.message.c_str());
    CHECK(game.machine().faults().empty());
    CHECK(!unknown_unbound);
}

// Status 0x1000 saved while a process of the item's class ran (the
// processes are not loaded): a security monitor (WATCHNS, WATCHEW) in use
// gets it cleared, or use() would do nothing (SEB4), and so does a keypad
// (KEYPADNS, KEYPADEW) saved during its KEYPAD script (IMPOSSIBLECODE: use()
// did nothing, the S selection skipped it); a running timer (TIMER)
// and a rolling roller (ROLLB_NS) get their loop started again (events 0x20
// and 0x21), which keeps the bit. A one-shot timer (QHi bit 0 clear) clears
// it itself once its delay is over: it runs, as it never would without.
void test_saved_busy_items(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.new_game(0);
    game.update(kFrameUs);
    World& w = game.world();
    const UsecodeFile& uc = game.machine().usecode();
    ObjId monitor = 0, timer = 0, roller = 0, keypad = 0;
    int delay = 0;
    w.for_each([&](const Item& i) {
        if (i.parent || !uc.has_class(i.shape)) return;
        const std::string cls = uc.class_name(i.shape);
        if (!monitor && (cls == "WATCHNS" || cls == "WATCHEW")) monitor = i.id;
        if (!keypad && (cls == "KEYPADNS" || cls == "KEYPADEW")) keypad = i.id;
        // The delay: map array * 256 + NPC number (TIMER_00C0); none ends
        // at once.
        const int d = i.map_number * 256 + i.npc_number;
        if (!timer && cls == "TIMER" && d > 0 && d < 600 && !((i.quality >> 8) & 1)) timer = i.id, delay = d;
        if (!roller && (cls == "ROLLB_NS" || cls == "ROLLB_EW")) roller = i.id;
    });
    std::printf("saved busy: monitor %u, keypad %u, timer %u (delay %d), roller %u\n", monitor, keypad, timer, delay,
                roller);
    CHECK(monitor != 0 && keypad != 0 && timer != 0 && roller != 0);
    if (!monitor || !keypad || !timer || !roller) return;
    for (ObjId id : {monitor, keypad, timer, roller}) w.get(id)->flags |= 0x1000;
    game.save_game(LoadScreen::kNames);
    game.load_save_file(saves_dir() / ("SAVEGAME." + std::to_string(LoadScreen::kNames)));
    World& loaded = game.world();
    CHECK(loaded.get(monitor) != nullptr && !(loaded.get(monitor)->flags & 0x1000));
    CHECK(loaded.get(keypad) != nullptr && !(loaded.get(keypad)->flags & 0x1000));
    const auto runs = [&](ObjId id) {
        int n = 0;
        game.kernel().for_each_process([&](const Process& p) { n += p.owner() == id; });
        return n;
    };
    CHECK(runs(roller) >= 1 && (loaded.get(roller)->flags & 0x1000));
    CHECK(loaded.get(timer)->flags & 0x1000);
    for (int i = 0; i < 4 * delay + 60 && (loaded.get(timer)->flags & 0x1000); ++i) game.update(kFrameUs);
    CHECK(!(loaded.get(timer)->flags & 0x1000));
}

// A monitor switched off in its map (status 0x1000 in FIXED.DAT: maps 5,
// 11 and 19) keeps the bit through a load, and gets it back from a save
// that lost it ("MISSION 6 5", map 11): where the player stood, the S
// selection then offers the terminal's screen (MONITNS 0x102), not its foot
// (WATCHNS 0x4C6), nearer, whose use did nothing visible.
void test_switched_off_monitor(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.set_start(11, 0x1E);
    game.new_game(0);
    game.update(kFrameUs);
    const auto find = [](const World& w, std::uint16_t shape, std::int32_t x, std::int32_t y) {
        ObjId found = 0;
        w.for_each([&](const Item& i) {
            if (i.shape == shape && i.x == x && i.y == y && !i.parent) found = i.id;
        });
        return found;
    };
    const auto off = [&find](const World& w) {
        const Item* foot = w.get(find(w, 0x4C6, 3279, 30319));
        return foot && (foot->flags & 0x1000);
    };
    const bool fresh = off(game.world());
    const auto reload = [&game] {
        game.save_game(LoadScreen::kNames);
        game.load_save_file(saves_dir() / ("SAVEGAME." + std::to_string(LoadScreen::kNames)));
    };
    reload();
    const bool kept = off(game.world());
    if (Item* foot = game.world().get(find(game.world(), 0x4C6, 3279, 30319))) foot->flags &= ~0x1000;
    reload();
    World& w = game.world();
    const bool restored = off(w);
    const ObjId screen = find(w, 0x102, 3247, 30255);
    w.move_item(1, 3269, 30369, 0);
    start_selection(w, false);
    const ObjId first = w.state.selection.items.empty() ? 0 : w.state.selection.items.front();
    cancel_selection(w);
    std::printf("switched-off monitor: bit %d in the map, %d after a load, %d back after a lost one; first offered %u (screen %u)\n",
                fresh, kept, restored, first, screen);
    CHECK(fresh && kept && restored);
    CHECK(screen != 0 && first == screen);
}

// Wall guns saved firing (status 0x1000, their loop in event 0x20: No
// Remorse issue #41): one of each class, put by the player, gets its loop
// started again on load, the MLGUN saved on a shot frame (4) from its rest
// frame (0). Damaged ones (LAZER frame 5, DUCK 5, SCIGUN 10, MLGUN 10) stay
// silent with their frame. One gun a game: side by side, they shoot each
// other down (their event 0x06 ends their loop).
void test_wall_guns_after_load(const std::filesystem::path& data) {
    struct Gun {
        std::uint16_t shape;
        std::uint8_t frame;
        bool live;
    };
    static constexpr Gun kGuns[] = {
        {0x19B, 1, true},  {0x19C, 0, true},  {0x196, 4, true},  {0x19A, 4, true},  {0x5BC, 0, true},
        {0x5E3, 6, true},  {0x5F1, 0, true},  {0x5F2, 0, true},  {0x5F3, 0, true},  {0x5F4, 0, true},
        {0x617, 0, true},  {0x618, 0, true},  {0x61D, 4, true},  {0x61E, 1, true},  {0x19C, 5, false},
        {0x196, 5, false}, {0x5BC, 10, false}, {0x61D, 10, false},
    };
    for (const Gun& g : kGuns) {
        Game game(data, saves_dir());
        game.new_game(0);
        game.update(kFrameUs);
        World& w = game.world();
        const Item* player = w.get(1);
        CHECK(player != nullptr);
        if (!player) return;
        const ObjId id = w.create(g.shape, g.frame);
        CHECK(id != 0);
        if (!id) return;
        w.pop_to_coords(player->x + 160, player->y - 160, player->z);
        w.get(id)->flags |= 0x1000;
        game.save_game(LoadScreen::kNames);
        game.load_save_file(saves_dir() / ("SAVEGAME." + std::to_string(LoadScreen::kNames)));
        World& loaded = game.world();
        const std::uint16_t rest = loaded.get(id) ? loaded.get(id)->frame : 0xFFFF;
        for (int f = 0; f < 30; ++f) game.update(kFrameUs);
        const Item* gun = loaded.get(id);
        CHECK(gun != nullptr);
        if (!gun) continue;
        int runs = 0;
        game.kernel().for_each_process([&](const Process& p) { runs += p.owner() == id; });
        std::printf("wall guns after load: %s saved at frame %u, loaded at %u, now %u, status 0x%04X, %d processes\n",
                    game.machine().usecode().class_name(g.shape).c_str(), g.frame, rest, gun->frame, gun->flags, runs);
        CHECK((gun->flags & kItemFastArea) != 0);
        if (g.live) CHECK(runs >= 1 && (gun->flags & 0x1000));
        else CHECK(runs == 0 && gun->frame == g.frame);
        if (g.shape == 0x61D && g.live) CHECK(rest == 0);
        CHECK(game.machine().faults().empty());
    }
}

// Issue #6, the golden spider mine (item 0x11E, CRU_MINE): its event 0x20
// makes the crawler 0x65, which runs at an NPC in sight. Before each step it
// waits while getRangeIfVisible(target, target) is not 0; the port answered
// the distance to the NPC's raised top (5 for some shapes) instead of 0, as
// it took a sweep that meets nothing for a sight: the crawler never moved.
// And saved on its way, it stood still after a load, its loop dropped.
void test_spider_mine(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.new_game(0);
    for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
    World& w = game.world();
    // No item sees itself.
    int self_seen = 0;
    w.for_each([&](const Item& i) {
        if (is_npc_id(i.id) && !i.off_map && !i.parent && range_if_visible(w, i.id, i.id) != 0) ++self_seen;
    });
    CHECK(self_seen == 0);
    // A crawler and an NPC in its sight, the player out of the way.
    const Item* player = w.get(1);
    ObjId npc = 0;
    w.for_each([&](const Item& i) {
        if (!npc && is_npc_id(i.id) && i.id != 1 && !i.off_map && !i.parent && !w.is_dead(i.id)) npc = i.id;
    });
    CHECK(npc != 0);
    if (!npc || !player) return;
    const World::Point at{player->x, player->y, player->z};
    const ObjId probe = w.create(0x65, 0);
    w.pop_to_coords(at.x, at.y, at.z);
    bool placed = false;
    int place_dir = 0, place_distance = 0;
    for (int dir = 0; dir < 16 && !placed; dir += 2) {
        for (int distance = 480; distance >= 320 && !placed; distance -= 32) {
            w.move_item(probe, at.x + kDirectionDx[dir] * 160, at.y + kDirectionDy[dir] * 160, at.z);
            w.move_item(npc, at.x + kDirectionDx[dir] * distance, at.y + kDirectionDy[dir] * distance, at.z);
            placed = range_if_visible(w, probe, npc) != 0;
            place_dir = dir;
            place_distance = distance;
        }
    }
    w.destroy(probe);
    CHECK(placed);
    if (!placed) return;
    w.move_item(1, at.x - kDirectionDx[place_dir] * 160, at.y - kDirectionDy[place_dir] * 160, at.z);
    const ObjId mine = w.create(0x11E, 0);
    w.pop_to_coords(at.x + kDirectionDx[place_dir] * 160, at.y + kDirectionDy[place_dir] * 160, at.z);
    const std::uint8_t args[] = {static_cast<std::uint8_t>(mine), static_cast<std::uint8_t>(mine >> 8)};
    CHECK(w.hooks().call_class_event && w.hooks().call_class_event("CRU_MINE", 0x20, mine, args));
    const auto crawler = [&] {
        const Item* found = nullptr;
        w.for_each([&](const Item& i) {
            if (i.shape == 0x65 && !i.parent && (i.flags & 0x80)) found = &i;
        });
        return found;
    };
    const auto gap = [&](const Item* c) {
        const Item* target = w.get(npc);
        return c && target ? std::max(std::abs(c->x - target->x), std::abs(c->y - target->y)) : 0;
    };
    const int start_gap = gap(crawler());
    CHECK(start_gap != 0);
    // Its first search, then a few steps.
    int moved_gap = start_gap;
    for (int f = 0; f < 600 && crawler() && moved_gap > start_gap - 48; ++f) {
        game.update(kFrameUs);
        moved_gap = gap(crawler());
    }
    std::printf("spider mine: NPC %u (shape %X) at dir %d, %d away; crawler %d -> %d from it\n", npc,
                w.get(npc)->shape, place_dir, place_distance, start_gap, moved_gap);
    CHECK(crawler() && moved_gap <= start_gap - 48);
    if (!crawler()) return;
    game.save_game(LoadScreen::kNames);
    game.load_save_file(saves_dir() / ("SAVEGAME." + std::to_string(LoadScreen::kNames)));
    World& loaded = game.world();
    const auto loaded_crawler = [&] {
        const Item* found = nullptr;
        loaded.for_each([&](const Item& i) {
            if (i.shape == 0x65 && !i.parent && (i.flags & 0x80)) found = &i;
        });
        return found;
    };
    const Item* c = loaded_crawler();
    CHECK(c != nullptr);
    const int saved_gap = c && loaded.get(npc) ? std::max(std::abs(c->x - loaded.get(npc)->x), std::abs(c->y - loaded.get(npc)->y)) : 0;
    int after_gap = saved_gap;
    for (int f = 0; f < 600 && loaded_crawler(); ++f) {
        game.update(kFrameUs);
        const Item* now = loaded_crawler();
        if (now && loaded.get(npc))
            after_gap = std::max(std::abs(now->x - loaded.get(npc)->x), std::abs(now->y - loaded.get(npc)->y));
    }
    std::printf("spider mine after load: %d from the NPC, then %d, crawler %s\n", saved_gap, after_gap,
                loaded_crawler() ? "still there" : "exploded");
    CHECK(!loaded_crawler() || after_gap < saved_gap - 48);
    CHECK(game.machine().faults().empty());

    // The spider bomb (0x560, CRU_SPID): its crawler 0x584 heads where the
    // kneeling player faces, and goes on after a load.
    const Item* p = loaded.get(1);
    const ObjId bomb = loaded.create(0x560, 0);
    loaded.pop_to_coords(p->x + kDirectionDx[place_dir] * 64, p->y + kDirectionDy[place_dir] * 64, p->z);
    loaded.npc_record(1)[npc::kDirection] = static_cast<std::uint8_t>(place_dir);
    set_kneeling(loaded, 1, 0x2E, true);
    const std::uint8_t bomb_args[] = {static_cast<std::uint8_t>(bomb), static_cast<std::uint8_t>(bomb >> 8)};
    CHECK(loaded.hooks().call_class_event("CRU_SPID", 0x20, bomb, bomb_args));
    const auto bomb_crawler = [&game]() -> World::Point {
        World::Point at{-1, -1, -1};
        game.world().for_each([&](const Item& i) {
            if (i.shape == 0x584 && !i.parent && (i.flags & 0x80)) at = {i.x, i.y, i.z};
        });
        return at;
    };
    for (int f = 0; f < 30; ++f) game.update(kFrameUs);
    const World::Point before_save = bomb_crawler();
    game.save_game(LoadScreen::kNames);
    game.load_save_file(saves_dir() / ("SAVEGAME." + std::to_string(LoadScreen::kNames)));
    const World::Point loaded_at = bomb_crawler();
    for (int f = 0; f < 30; ++f) game.update(kFrameUs);
    const World::Point later = bomb_crawler();
    std::printf("spider bomb after load: (%d, %d) saved, (%d, %d) loaded, (%d, %d) 30 frames later\n", before_save.x,
                before_save.y, loaded_at.x, loaded_at.y, later.x, later.y);
    // Loaded where it was saved, give or take the step the new loop takes
    // at once.
    CHECK(before_save.x >= 0 && std::abs(loaded_at.x - before_save.x) <= 8 && std::abs(loaded_at.y - before_save.y) <= 8);
    CHECK(later.x >= 0 && (later.x != loaded_at.x || later.y != loaded_at.y));
    CHECK(game.machine().faults().empty());
}

// The autosave of the right code (port addition) waits for the end of the
// KEYPAD script: taken when the keypad closed, it held the keypad's busy
// bit (0x1000) and a door not yet opened, so once loaded the keypad was
// dead and the door shut for good (IMPOSSIBLECODE). Saved afterwards, the
// keypad is solved (status 4) and free.
void test_keypad_autosave(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.config().autosave = true;
    game.new_game(0);
    game.update(kFrameUs);
    World& w = game.world();
    const UsecodeFile& uc = game.machine().usecode();
    ObjId keypad = 0;
    w.for_each([&](const Item& i) {
        if (keypad || i.parent || !uc.has_class(i.shape) || i.map_number == 0) return;
        const std::string cls = uc.class_name(i.shape);
        if (cls == "KEYPADNS" || cls == "KEYPADEW") keypad = i.id;
    });
    CHECK(keypad != 0);
    if (!keypad) return;
    const auto autosave = saves_dir() / ("SAVEGAME." + std::to_string(Game::kAutoSave));
    std::filesystem::remove(autosave);
    use_item(w, keypad);
    for (int f = 0; f < 3; ++f) game.update(kFrameUs);
    const auto* gump = dynamic_cast<const KeypadGump*>(game.screen());
    CHECK(gump != nullptr);
    if (!gump) return;
    const int code = gump->code();
    static constexpr std::uint8_t kDigitScancodes[10] = {0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A};
    const auto press = [&game](std::uint8_t scancode, std::uint8_t ascii) {
        game.key(scancode, false, true, 0, ascii);
        game.key(scancode, false, false, 0, ascii);
        game.update(kFrameUs);
    };
    for (const char c : std::to_string(code)) press(kDigitScancodes[c - '0'], static_cast<std::uint8_t>(c));
    press(0x1C, 0x0D);
    std::printf("keypad autosave: keypad %u, code %d, closed %d, flags %04X\n", keypad, code, game.screen() == nullptr,
                w.get(keypad)->flags);
    CHECK(!game.screen() && (w.get(keypad)->flags & 0x1000) && !std::filesystem::exists(autosave));
    for (int f = 0; f < 600 && !std::filesystem::exists(autosave); ++f) game.update(kFrameUs);
    CHECK(std::filesystem::exists(autosave));
    if (!std::filesystem::exists(autosave)) return;
    game.load_save(Game::kAutoSave);
    const std::uint16_t flags = game.world().get(keypad)->flags;
    std::printf("keypad autosave: loaded flags %04X\n", flags);
    CHECK(!(flags & 0x1000) && (flags & 0x0004));
}

// The datalink (DATALINK use()) hides the status bar, then on some maps has
// FLICTEST play a movie and shows nothing again: the movie intrinsic
// (1448:0B5A) does, its WORLD_1008_0ff1(1) shows the bar whatever its state
// before. During the movie the bar is hidden; afterwards the cursor is too.
void test_movie_shows_status_bar(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.new_game(0);
    for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
    World& w = game.world();
    CHECK(!game.in_movie() && w.state.status_bar_visible);
    w.state.status_bar_visible = false;  // CruStatusGump::I_hideStatusGump
    game.play_movie("1a", MovieKind::kCutscene);
    CHECK(game.in_movie() && !w.state.status_bar_visible && !game.cursor().visible());
    game.update(kFrameUs);  // the first frame: a key before it is not seen
    game.key(0x01, false, true, 0, 0x1B);
    for (int i = 0; game.in_movie() && i < 200; ++i) game.update(kFrameUs);
    game.key(0x01, false, false, 0);
    CHECK(!game.in_movie());
    CHECK(w.state.status_bar_visible);
    CHECK(!game.cursor().visible());
}

// A shot at a floor mine (FLORMINE, shape 0x29F, 1 high, lying 1 above the
// floor) whose spread takes it down to z 0 under the mine: the step that
// ends at z 0 is swept in parts of 16 (SPRITE_1150_123B), meets the mine on
// the way down and blows it up (shape 0x58). The port ended such a step on
// nothing, unswept: mines on a floor at z 0 could not be shot.
void test_shot_floor_mine(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.new_game(0);
    for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
    World& w = game.world();
    const Item* player = w.get(1);
    const ObjId mine = w.create(0x29F, 0);
    CHECK(mine != 0);
    if (!mine) return;
    // A place with a clear line from the player's chest to the mine.
    const World::Point start{player->x, player->y, player->z + 40};
    World::Point target{};
    bool clear = false;
    for (int dir = 0; dir < 16 && !clear; dir += 2) {
        for (int distance = 160; distance >= 64 && !clear; distance -= 32) {
            w.move_item(mine, player->x + kDirectionDx[dir] * distance, player->y + kDirectionDy[dir] * distance,
                        player->z + 1);
            target = aim_point(w, 1, mine);
            const SweepResult line = sweep(w, kProjectileShape, 1, start, target, kSweepNoGround);
            clear = line.ok && line.blocker == 0;
        }
    }
    CHECK(clear);
    target.z = 0;
    game.kernel().add(std::make_unique<ProjectileProcess>(w, game.animations(), 1, start, target, 2, 20, 0));
    for (int i = 0; i < 120 && game.kernel().count_processes(0, ProjectileProcess::kType) != 0; ++i)
        game.update(kFrameUs);
    const Item* after = w.get(mine);
    std::printf("floor mine: player z %d, aimed at (%d, %d, 0), mine's shape now %X\n", player->z, target.x,
                target.y, after ? after->shape : 0);
    CHECK(game.kernel().count_processes(0, ProjectileProcess::kType) == 0);
    CHECK(!after || after->shape != 0x29F);
}

// The shots of fire type 0x14 (weapon 0x198) show frames dir * 3 + 0xDC of
// shape 0x1D9, 0x100..0x10B from direction 12 on (the original's sprites
// keep 16-bit frames). The port's sprite items kept 8 bits: shot north-west
// to north, they showed frames 0..11, the blue bolts of fire type 5.
void test_shot_frames_past_255(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.new_game(0);
    for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
    World& w = game.world();
    for (const int dir : {4, 12, 15}) {
        // The muzzle in front of him, out of his own box.
        const Pid pid = fire_weapon(game.kernel(), w, game.animations(), 1, kDirectionDx[dir] * 48,
                                    kDirectionDy[dir] * 48, 40, dir, 0x14, false);
        int frame = -1;
        w.for_each([&](const Item& i) {
            if (i.shape == kProjectileShape && i.sprite_only) frame = i.frame;
        });
        const int first = dir * 3 + 0xDC;
        std::printf("fire type 0x14 to direction %d: pid %u, frame 0x%X (0x%X..0x%X)\n", dir, pid, frame, first,
                    first + 2);
        CHECK(pid != 0 && frame >= first && frame <= first + 2);
        if (Process* p = game.kernel().get(pid)) p->terminate();  // the next shot is the only sprite
        game.update(kFrameUs);
    }
}

// Port addition (barrel_leaks.hpp): an explosive barrel (BARRELUP 0xAA) put
// by the player in a new game takes 150 damage before it blows up (BARREL,
// ITEM_066B); with the option bullets do it 3/5 of their damage. Each bullet
// before the last pierces it: its fuel runs out into a pool on the floor,
// which catches fire when the barrel explodes, burns and leaves a burnt
// stain. Whoever stands in the fire catches fire and burns.
void test_barrel_leaks(const std::filesystem::path& data) {
    CHECK(barrel_bullet_damage(0xAA, 20, 2) == 12 && barrel_bullet_damage(0x153, 1, 0xB) == 1);
    CHECK(barrel_bullet_damage(0xAA, 20, 4) == 20 && barrel_bullet_damage(0x1FD, 20, 2) == 20);
    Game game(data, saves_dir());
    game.config().barrel_leaks = true;
    game.new_game(0);
    for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
    World& w = game.world();
    w.state.difficulty = 3;
    const Item* player = w.get(1);
    const ObjId barrel = w.create(0xAA, 0);
    CHECK(barrel != 0 && player);
    if (!barrel || !player) return;
    // A free place on the player's floor, in sight (the barrel shows at
    // its middle), shot from in front of it (towards +x, +y) so that the
    // holes face the camera.
    World::Point start{};
    bool clear = false;
    for (int ring = 64; ring <= 512 && !clear; ring += 32) {
        for (int k = 0; k < 16 && !clear; ++k) {
            const World::Point at{player->x + kDirectionDx[k] * ring, player->y + kDirectionDy[k] * ring, player->z};
            if (!position_free(w, 0xAA, at)) continue;
            w.move_item(barrel, at.x, at.y, at.z);
            start = {at.x + 64, at.y + 64, at.z + 30};
            if (!position_free(w, kProjectileShape, start)) continue;
            const SweepResult line = sweep(w, kProjectileShape, 1, start, aim_point(w, 1, barrel), kSweepNoGround);
            if (line.blocker != barrel) continue;
            const Camera camera{world_from_usecode(at.x), world_from_usecode(at.y), at.z};
            const auto list = build_display_list(w, game.shapes(), camera, 640, 480);
            const auto on_top = pick(list, 320 - 8, 240 - 16);
            clear = !on_top.empty() && list[on_top.back()].item->id == barrel;
        }
    }
    CHECK(clear);
    if (!clear) return;
    Surface8 screen(Game::kScreenWidth, Game::kScreenHeight);
    const auto run = [&](int frames) {
        for (int f = 0; f < frames; ++f) {
            game.update(kFrameUs);
            game.render(screen);
        }
    };
    // A level shot from (dx, dy, dz) off the barrel's anchor.
    const auto fire = [&](int dx, int dy, int dz) {
        const World::Point at = w.location(*w.get(barrel));
        const World::Point from{at.x + dx, at.y + dy, at.z + dz};
        World::Point target = aim_point(w, 1, barrel);
        target.z = from.z;
        game.kernel().add(std::make_unique<ProjectileProcess>(w, game.animations(), 1, from, target, 2, 40, 0));
        for (int i = 0; i < 60 && game.kernel().count_processes(0, ProjectileProcess::kType) != 0; ++i) run(1);
    };
    const BarrelLeaks& leaks = game.barrel_leaks();
    const World::Point spot = w.location(*w.get(barrel));
    const auto picture = [&](const char* name) {
        w.set_camera(spot.x, spot.y, spot.z);
        shot(game, name);
    };
    fire(64, 64, 30);
    run(90);
    CHECK(leaks.barrels().size() == 1 && leaks.pools().size() == 1);
    if (leaks.barrels().size() != 1 || leaks.pools().size() != 1) return;
    const double full = leaks.barrels()[0].height * 0.9;
    const auto extent = [&] {
        double r = 0;
        for (const BarrelLeaks::Lobe& l : leaks.pools()[0].lobes) r = std::max(r, l.r);
        return r;
    };
    const double first = extent();
    std::printf("barrel leaks: a hole, level %.1f of %.1f, pool %.1f\n", leaks.barrels()[0].level, full, first);
    CHECK(leaks.barrels()[0].holes.size() == 1 && leaks.barrels()[0].holes[0].started);
    CHECK(leaks.barrels()[0].level < full && first > 4);
    picture("barrel_leak_1.png");
    // Lower down, from the sides: those jets are stronger.
    fire(90, 20, 12);
    fire(20, 90, 20);
    run(60);
    picture("barrel_leak_3.png");
    run(340);
    const double later = extent();
    std::printf("barrel leaks: %zu holes, level %.1f, pool %.1f\n", leaks.barrels()[0].holes.size(),
                leaks.barrels()[0].level, later);
    CHECK(w.get(barrel) && w.get(barrel)->shape == 0xAA && later > first);
    CHECK(!leaks.pools()[0].burning);
    picture("barrel_leak_later.png");
    // The pool mirrors the barrel and the door behind it.
    std::printf("barrel leaks: %zu pool pixels mirror the scene\n", leaks.reflected());
    CHECK(leaks.reflected() > 50);
    // The Silencer out of the blast's reach.
    World::Point away = w.location(*w.get(1));
    bool far = false;
    for (int ring = 720; ring <= 1600 && !far; ring += 32) {
        for (int k = 0; k < 16 && !far; ++k) {
            const World::Point at{spot.x + kDirectionDx[k] * ring / 2, spot.y + kDirectionDy[k] * ring / 2, spot.z};
            far = position_free(w, w.get(1)->shape, at, nullptr, 1);
            if (far) away = at;
        }
    }
    CHECK(far);
    w.move_item(1, away.x, away.y, away.z);
    // A second barrel by the first, never shot: the blast sets it off, and
    // it throws its own burning drops.
    const ObjId second = w.create(0xAA, 2);
    bool beside = false;
    for (int k = 0; k < 16 && second && !beside; ++k) {
        const World::Point at{spot.x + kDirectionDx[k] * 40, spot.y + kDirectionDy[k] * 40, spot.z};
        beside = (kDirectionDx[k] < 0 || kDirectionDy[k] < 0) && position_free(w, 0xAA, at, nullptr, second);
        if (beside) w.move_item(second, at.x, at.y, at.z);
    }
    CHECK(beside);
    // 3/5 of the damage: about 1.7 times as many shots (4 without the option).
    int shots = 3;
    for (; shots < 30 && w.get(barrel) && w.get(barrel)->shape == 0xAA; ++shots) {
        fire(64, 64, 30);
        run(10);
    }
    CHECK(!w.get(barrel) || w.get(barrel)->shape != 0xAA);
    std::size_t most_drops = leaks.drops().size();
    for (int f = 0; f < 40; ++f) {
        run(1);
        most_drops = std::max(most_drops, leaks.drops().size());
        if (f == 6) picture("barrel_drops.png");  // the burning drops in flight
    }
    const bool chained = !w.get(second) || w.get(second)->shape != 0xAA;
    std::printf("barrel leaks: second barrel %s, up to %zu drops in flight, %zu pools, %zu fires on walls\n",
                chained ? "blown up" : "standing", most_drops, leaks.pools().size(), leaks.wall_fires().size());
    CHECK(chained && most_drops > 10 && leaks.pools().size() + leaks.wall_fires().size() > 3);
    CHECK(leaks.barrels().empty() && !leaks.pools().empty() && leaks.pools()[0].burning);
    const std::size_t patches = leaks.pools().empty() ? 0 : leaks.pools()[0].patches.size();
    std::printf("barrel leaks: exploded after %d shots, pool burning in %zu patches, %zu lights\n", shots, patches,
                leaks.lights(w).size());
    CHECK(shots >= 7 && patches > 4 && !leaks.lights(w).empty());
    picture("barrel_fire.png");
    // The Silencer walks into the fire: he catches fire and burns, and
    // goes out a second after he left it.
    const int hp = w.npc_hp(1);
    w.move_item(1, spot.x, spot.y, spot.z);
    run(45);
    const int burnt_hp = w.npc_hp(1);
    std::printf("barrel leaks: the Silencer in the fire, %s, hit points %d -> %d\n",
                leaks.on_fire(1) ? "on fire" : "not on fire", hp, burnt_hp);
    CHECK(leaks.on_fire(1) && burnt_hp < hp);
    picture("barrel_person_fire.png");
    w.move_item(1, away.x, away.y, away.z);
    run(BarrelLeaks::kAfterBurn + 5);
    CHECK(!leaks.on_fire(1));
    if (!g_png_dir.empty()) {
        game.config().lighting = true;
        w.set_camera(spot.x, spot.y, spot.z);
        game.render(screen);
        std::vector<std::uint32_t> argb;
        if (game.render_lit(screen, argb)) {
            std::vector<std::uint8_t> rgb(argb.size() * 3);
            for (std::size_t i = 0; i < argb.size(); ++i) {
                rgb[i * 3] = static_cast<std::uint8_t>(argb[i] >> 16);
                rgb[i * 3 + 1] = static_cast<std::uint8_t>(argb[i] >> 8);
                rgb[i * 3 + 2] = static_cast<std::uint8_t>(argb[i]);
            }
            write_png_rgb(g_png_dir / "barrel_fire_lit.png", screen.width, screen.height, rgb.data());
        }
        game.config().lighting = false;
    }
    run(900);
    CHECK(!leaks.pools().empty() && leaks.pools()[0].burnt && leaks.lights(w).empty());
    picture("barrel_burnt.png");
    if (!g_png_dir.empty()) {
        std::printf("barrel leaks: %zu stains of burning drops on the walls in view\n", leaks.walls_shown());
        CHECK(leaks.walls_shown() > 0);
    }
    CHECK(game.machine().faults().empty() && game.machine().unbound_intrinsic_calls().empty());
}

// Port lighting: No Regret's lantern (wall lamp 0x2A0 frame 8; 0..9 whole,
// 10..19 broken) put by the player in a new game lights from its bulb, and
// goes out once broken (frame 18).
void test_fixture_lights(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.new_game(0);
    for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
    World& w = game.world();
    CHECK(!w.remorse());
    const Item* player = w.get(1);
    const ObjId lamp = w.create(0x2A0, 8);
    CHECK(lamp != 0 && player);
    if (!lamp || !player) return;
    w.move_item(lamp, player->x + 64, player->y + 64, player->z + 40);
    const auto xform = XformTable::load(data / "STATIC/XFORMPAL.DAT");
    WorldLighting lighting(game.shapes(), xform);
    auto lamp_lights = [&] {
        const Camera camera{world_from_usecode(player->x), world_from_usecode(player->y), player->z};
        const int left = ((camera.x - camera.y) >> 2) - 320, top = (((camera.x + camera.y) >> 3) - camera.z) - 240;
        const auto list = build_display_list(w, game.shapes(), View{left, top}, 640, 480);
        Surface8 screen(640, 480);
        draw_display_list(screen, list, &xform);
        const LightingOptions opt;
        lighting.capture(w, list, screen, left, top, game.palette(), opt, 0);
        std::vector<std::uint32_t> argb(640 * 480);
        lighting.shade(w, screen, game.palette(), opt, {}, argb.data());
        int n = 0;
        for (const PointLight& l : lighting.lights()) n += l.owner == lamp;
        return n;
    };
    const int lit = lamp_lights();
    w.get(lamp)->frame = 18;  // broken
    const int broken = lamp_lights();
    std::printf("lantern: %d light(s) whole, %d broken\n", lit, broken);
    CHECK(lit == 1 && broken == 0);
}

// Port lighting: the ceiling lights (ceiling_lights.hpp). In a new game, the
// first mission's map (1), the room where the Silencer arrives has lamps
// under its ceiling: with the 3D lighting they light the view (lights of no
// item that lower the ambient light, not a liquid's), and none with the
// CEILING LIGHTS option off.
void test_ceiling_lights_in_game(const std::filesystem::path& data) {
    set_ceiling_lights_dirs({CRUSADER_CEILING_LIGHTS_DIR});  // as main() does, next to the executable
    Game game(data, saves_dir());
    game.config().lighting = true;
    game.new_game(0);
    for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
    for (int i = 0; i < 30; ++i) game.update(kFrameUs);
    const World& w = game.world();
    CHECK(!w.remorse() && w.current_map() == 1);
    Surface8 screen(Game::kScreenWidth, Game::kScreenHeight);
    std::vector<std::uint32_t> argb;
    const auto ceiling_lights_shown = [&](bool on) {
        game.config().ceiling_lights = on;
        game.render(screen);
        if (!game.render_lit(screen, argb) || !game.lighting()) return -1;
        int n = 0;
        for (const PointLight& l : game.lighting()->lights()) n += l.owner == 0 && l.dim > 0 && !l.liquid;
        return n;
    };
    const int on = ceiling_lights_shown(true), off = ceiling_lights_shown(false);
    game.config().ceiling_lights = true;
    std::printf("ceiling lights: %d in view in the arrival room, %d with the option off\n", on, off);
    CHECK(on > 0 && off == 0);
}

// A map of FIXED.DAT as the lighting sees it, without the game: its items
// found by shape and place (world units, as the map editor shows them).
struct LitMap {
    std::vector<ShapeInfo> typeflags;
    World w;
    FlexArchive shapes_flex;
    ShapeCache shapes;
    XformTable xform;
    Palette palette;
    WorldLighting lighting;

    LitMap(const std::filesystem::path& data, std::size_t map)
        : typeflags(load_typeflags(data / "STATIC/TYPEFLAG.DAT")),
          w(typeflags),
          shapes_flex(FlexArchive::open(data / "STATIC/SHAPES.FLX")),
          shapes(shapes_flex, ShapeLayout::World),
          xform(XformTable::load(data / "STATIC/XFORMPAL.DAT")),
          palette(Palette::load(data / "STATIC/GAMEPAL.PAL")),
          lighting(shapes, xform) {
        w.load_fixed_map(FlexArchive::open(data / "STATIC/FIXED.DAT"), map);
        w.expand_glob_eggs(FlexArchive::open(data / "STATIC/GLOB.FLX"));
    }

    ObjId find(std::uint16_t shape, std::int32_t x, std::int32_t y) const {
        ObjId found = 0;
        w.for_each([&](const Item& i) {
            if (i.shape == shape && world_from_usecode(i.x) == x && world_from_usecode(i.y) == y) found = i.id;
        });
        return found;
    }

    // The lights of item `id`, and the puffs in view, on a 640x480 view
    // centred on it at game tick `ticks`.
    std::vector<PointLight> lights_of(ObjId id, std::uint32_t ticks = 0) {
        const Item& item = *w.get(id);
        const Camera camera{world_from_usecode(item.x), world_from_usecode(item.y), item.z};
        const int left = ((camera.x - camera.y) >> 2) - 320, top = (((camera.x + camera.y) >> 3) - camera.z) - 240;
        const auto list = build_display_list(w, shapes, View{left, top}, 640, 480);
        Surface8 screen(640, 480);
        draw_display_list(screen, list, &xform);
        const LightingOptions opt;
        lighting.capture(w, list, screen, left, top, palette, opt, ticks);
        std::vector<std::uint32_t> argb(640 * 480);
        lighting.shade(w, screen, palette, opt, {}, argb.data());
        std::vector<PointLight> out;
        for (const PointLight& l : lighting.lights())
            if (l.owner == id) out.push_back(l);
        return out;
    }
};

// Port lighting: No Regret has No Remorse's wall lamps 0xBC (map 2: the
// floodlight at 48062, 49246, frame 0; 1, 4 caged red lamps, 2, 5 red
// lanterns, 6..11 broken) and its alarm lights, and adds alert beacons. On
// map 1, the alarm box at 31038, 12286 (0x477, frame 1) is dark until an
// alert (frame 3), and so is the beacon at 20574, 12350 (0x663, frame 1),
// which an alert turns into the sweeping red one (0x660).
void test_wall_lamps_and_alarms(const std::filesystem::path& data) {
    {
        LitMap m(data, 2);
        const ObjId flood = m.find(0x0BC, 48062, 49246);
        CHECK(flood != 0);
        if (!flood) return;
        const auto white = m.lights_of(flood);
        m.w.get(flood)->frame = 1;
        const auto red = m.lights_of(flood);
        m.w.get(flood)->frame = 6;
        const auto broken = m.lights_of(flood);
        std::printf("wall lamp 0xBC: %zu light(s) as a floodlight, %zu as a red lamp, %zu broken\n", white.size(),
                    red.size(), broken.size());
        CHECK(white.size() == 1 && red.size() == 1 && broken.empty());
        if (white.size() == 1) CHECK(white[0].color.z >= white[0].color.x);
        if (red.size() == 1) CHECK(red[0].color.x > 2 * red[0].color.z);
    }
    LitMap m(data, 1);
    const ObjId box = m.find(0x477, 31038, 12286), beacon = m.find(0x663, 20574, 12350);
    CHECK(box != 0 && beacon != 0);
    if (!box || !beacon) return;
    CHECK(m.lights_of(box).empty() && m.lights_of(beacon).empty());
    set_alert(m.w, true);
    CHECK(m.w.get(box)->frame == 3 && m.w.get(beacon)->shape == 0x660);
    const auto box_lit = m.lights_of(box, 8), beacon_lit = m.lights_of(beacon, 8);
    std::printf("alert: alarm box %zu light(s), beacon %zu\n", box_lit.size(), beacon_lit.size());
    CHECK(box_lit.size() == 1 && beacon_lit.size() == 1);
    if (beacon_lit.size() == 1) CHECK(beacon_lit[0].color.x > 4 * beacon_lit[0].color.y);
}

// Port lighting: No Regret's own lamps light, and go out when broken: the
// egg-shaped lamp of map 19, the standard lamp and the desk lamp of map 6,
// the red globe of map 5.
void test_regret_lamps(const std::filesystem::path& data) {
    struct Lamp {
        std::size_t map;
        std::uint16_t shape;
        std::int32_t x, y;
        std::uint16_t broken;
    };
    const Lamp lamps[] = {
        {19, 0x0BE, 54334, 53246, 2}, {6, 0x407, 5214, 5726, 3}, {6, 0x414, 4094, 13310, 3}, {5, 0x493, 30014, 22558, 2}};
    for (const Lamp& l : lamps) {
        LitMap m(data, l.map);
        const ObjId id = m.find(l.shape, l.x, l.y);
        CHECK(id != 0);
        if (!id) continue;
        const std::size_t lit = m.lights_of(id).size();
        m.w.get(id)->frame = l.broken;
        const std::size_t broken = m.lights_of(id).size();
        std::printf("lamp 0x%X: %zu light(s) whole, %zu broken\n", l.shape, lit, broken);
        CHECK(lit == 1 && broken == 0);
    }
}

// Port lighting: the debris the BK-16 leaves of a body (0x5FE, a 3 x 3 x 1
// box under a sprite 2 to 3 times as wide) lies on the floor: every pixel
// of it is a point of its box's top, past the box too. Its pixels off the
// box were an upright billboard: under the Silencer's lamp, a bright lozenge
// in a dark patch (save "MISSION 6 2", map 11).
void test_debris_lies_flat(const std::filesystem::path& data) {
    LitMap m(data, 11);
    const ObjId id = m.w.create(0x5FE, 2);
    CHECK(id != 0);
    if (!id) return;
    m.w.move_item(id, 9726 / 2, 10918 / 2, 96);
    const Item& item = *m.w.get(id);
    const Camera camera{world_from_usecode(item.x), world_from_usecode(item.y), item.z};
    const int left = ((camera.x - camera.y) >> 2) - 320, top = (((camera.x + camera.y) >> 3) - camera.z) - 240;
    const auto list = build_display_list(m.w, m.shapes, View{left, top}, 640, 480);
    Surface8 screen(640, 480);
    draw_display_list(screen, list, &m.xform);
    m.lighting.capture(m.w, list, screen, left, top, m.palette, LightingOptions{}, 0);
    int shown = 0, on_top = 0;
    for (const DrawItem& d : list) {
        if (d.item->id != id) continue;
        CHECK(d.frame->width > (d.x - d.x_left + d.y - d.y_far) / 4 + 8);  // spreads past its box
        for (int y = d.top; y < d.bottom; ++y)
            for (int x = d.left; x < d.right; ++x) {
                const int fx = d.mirrored ? d.right - 1 - x : x - d.left;
                if (d.frame->pixel(fx, y - d.top) < 0) continue;
                const auto p = m.lighting.surface_at(x, y);
                if (!p) continue;
                ++shown;
                on_top += std::abs(p->z - d.z_top * kLightZScale) < 0.01f;
            }
    }
    std::printf("BK-16 debris: %d of %d pixels on its top\n", on_top, shown);
    CHECK(shown > 500 && on_top == shown);
}

// The puffs in view of the last lights_of whose noise has features of `size`
// (the kind of smoke: 14 a fire's, 30 the haze of a glowing core).
int puffs_of_size(const LitMap& m, float size) {
    int n = 0;
    for (const PuffState& p : m.lighting.puffs_shown()) n += p.feature == size;
    return n;
}

// Port lighting: the electric arc between two transformers of map 2 (SHOCKEW
// at 48830, 49694) lights blue but not its empty frame 6, and so would a wall
// shocker's arc (SHOCKNS1, SHOCKEW1) in its place; on map 3, the jet
// of flame FLAME1 (0x43B at 38910, 22142) lights, but gives off no smoke (a
// flame trap's jet, low and flat out of a pipe: its smoke rose over the
// pipe, apart from the flames), and the glowing
// core on a generator (0x467 at 46366, 9854) lights and gives off a haze;
// the heater THERMAL2 of map 20 (0x4E8 at 56498, 41118) lights red, broken
// (1) not.
void test_arcs_and_fires(const std::filesystem::path& data) {
    {
        LitMap m(data, 2);
        const ObjId arc = m.find(0x1C2, 48830, 49694);
        CHECK(arc != 0);
        // The same arc as a wall shocker's (SHOCKNS1 0x459, SHOCKEW1 0x45A,
        // only made while someone touches the shocker): the same light.
        for (const std::uint16_t shape : {std::uint16_t{0x1C2}, std::uint16_t{0x1C9}, std::uint16_t{0x459}, std::uint16_t{0x45A}}) {
            if (!arc) break;
            m.w.get(arc)->shape = shape;
            m.w.get(arc)->frame = 0;
            const auto lit = m.lights_of(arc);
            m.w.get(arc)->frame = 6;
            const auto off = m.lights_of(arc);
            std::printf("arc 0x%X: %zu light(s), %zu in its empty frame\n", shape, lit.size(), off.size());
            CHECK(lit.size() == 1 && off.empty());
            if (lit.size() == 1) {
                CHECK(lit[0].color.z > lit[0].color.x);
                CHECK(lit[0].radius >= 700);
                CHECK(lit[0].halo >= 96);
                CHECK(lit[0].halo_gain >= 2.5f);
            }
        }
    }
    {
        LitMap m(data, 3);
        const ObjId flame = m.find(0x43B, 38910, 22142), core = m.find(0x467, 46366, 9854);
        CHECK(flame != 0 && core != 0);
        if (flame) {
            const auto lit = m.lights_of(flame, 120);
            const int smoke = puffs_of_size(m, 14);
            std::printf("flame: %zu light(s), %d puffs of smoke\n", lit.size(), smoke);
            CHECK(lit.size() == 1 && smoke == 0);
            if (lit.size() == 1) CHECK(lit[0].color.x > 2 * lit[0].color.z);
        }
        if (core) {
            const auto lit = m.lights_of(core, 120);
            const int haze = puffs_of_size(m, 30);
            std::printf("glowing core: %zu light(s), %d puffs of haze\n", lit.size(), haze);
            CHECK(lit.size() == 1 && haze >= 2);
        }
    }
    LitMap m(data, 20);
    const ObjId heater = m.find(0x4E8, 56498, 41118);
    CHECK(heater != 0);
    if (!heater) return;
    const auto lit = m.lights_of(heater);
    m.w.get(heater)->frame = 1;
    const auto broken = m.lights_of(heater);
    std::printf("heater: %zu light(s), %zu broken\n", lit.size(), broken.size());
    CHECK(lit.size() == 1 && broken.empty());
}

// Two transformers of map 7 broken together (TRANSFOR at 28463, 30479 and
// 28671, 30479): each one's gotHit fades the screen in from black, waits for
// the fade, then destroys the arcs within 160 of it. The second one's fade,
// started while the first one's ran, is never activated and ends at the next
// slice (1418:0000, 1038:070C): the arc only the second one reaches (SHOCKNS
// at 28639, 30591) goes too. It stayed, its transformer waiting for ever.
// A level made with the level editor (a mod's map with no mission egg),
// started with --map: no mission script fades the game palette in, so the
// port shows it at once. An original mission still starts black. An NPC the
// editor places (a MONSTER pair, type 4, that acts when its area is entered)
// appears at its place, and its pair's link is cleared.
void test_editor_level_shows(const std::filesystem::path& data) {
    const auto mod = std::filesystem::temp_directory_path() / "crusader_regret_tests_mod";
    std::filesystem::remove_all(mod);
    std::size_t slot = 0;
    std::pair<std::int32_t, std::int32_t> place_at;
    {
        // The start pad of map 1: its egg 0x1E and the glob of its cell.
        editor::Project project(data, mod);
        slot = project.free_map();
        const editor::Level map1 = project.load_map(1);
        std::int32_t ex = 0, ey = 0;
        for (const editor::LevelItem& i : map1.items) {
            if (i.shape == 0x194 && i.frame == 1 && i.quality_low() == 0x1E) ex = i.x, ey = i.y;
        }
        editor::Level level;
        for (const editor::LevelItem& i : map1.items) {
            const bool start_egg = i.shape == 0x194 && i.frame == 1 && i.quality_low() == 0x1E;
            const bool glob_here = i.shape == 0x10 && (i.x & ~0x1FF) == (ex & ~0x1FF) && (i.y & ~0x1FF) == (ey & ~0x1FF);
            if (start_egg || glob_here) level.items.push_back(i);
        }
        auto [place, kind] = editor::make_monster_pair(ex - 96, ey - 96, 0, 4, 0x40);
        level.items.push_back(place);
        level.items.push_back(kind);
        place_at = {place.x, place.y};
        CHECK(slot != 0 && level.items.size() >= 4);
        project.store_map(slot, level);
        project.save();
    }
    {
        Game game(data, saves_dir(), mod);
        game.set_start(static_cast<int>(slot), 0x1E);
        game.new_game(0);
        for (int f = 0; f < 30; ++f) game.update(kFrameUs);
        const World& w = game.world();
        CHECK(w.current_map() == static_cast<int>(slot));
        CHECK(w.state.screen_palette == w.state.game_palette && !w.state.cycle_paused);
        int npcs = 0, links = 0;
        w.for_each([&](const Item& i) {
            // It may have taken a step since.
            if (is_npc_id(i.id) && i.id != 1 && !i.off_map && std::abs(i.x - place_at.first) <= 64 &&
                std::abs(i.y - place_at.second) <= 64) {
                ++npcs;
            }
            if (i.shape == editor::kShapeMonster && (i.quality & 0xFF) == 0x40) ++links;
        });
        std::printf("editor level: %d NPC(s) by the MONSTER place, %d link(s) left\n", npcs, links);
        CHECK(npcs == 1 && links == 0);
    }
    {
        Game game(data, saves_dir());
        game.set_start(1, 0x1E);
        game.new_game(0);
        CHECK(game.world().state.screen_palette == Palette::filled(0, 0, 0));
    }
    std::filesystem::remove_all(mod);
}

// A switch linked to an energy wall the way the editor does it (Link by
// clicking: the same quality low, the wall's shape as the switch's target in
// its map and NPC numbers, and the setting the original maps use most on
// that shape), on a mod's map: used, it turns the wall off (a marker 0x476).
// Another one, set the same way on a MONSTER place that does not act when its
// area is entered, makes its NPC appear.
void test_editor_switch_wall(const std::filesystem::path& data) {
    editor::TriggerSettings settings;
    {
        const auto typeflags = load_typeflags(data / "STATIC/TYPEFLAG.DAT");
        const auto usecode = UsecodeFile::from_flex(FlexArchive::open(data / "USECODE/EUSECODE.FLX"));
        std::vector<bool> calls(0x800, false);
        for (std::uint16_t c = 0; c < 0x800; ++c) {
            calls[c] = usecode.has_class(c) && editor::code_calls_class(usecode.code(c), 0xA17);
        }
        editor::LevelInfo info;
        info.family = [&](std::uint16_t sh) -> std::uint8_t { return sh < typeflags.size() ? typeflags[sh].family : 0; };
        info.has_class = [&](std::uint16_t cid) { return usecode.has_class(cid); };
        const auto fixed = editor::FlexEntries::read((data / "STATIC/FIXED.DAT").string());
        std::vector<editor::Level> maps;
        for (std::size_t m = 1; m < fixed.entries.size() && m < 256; ++m) {
            if (!fixed.entries[m].empty()) maps.push_back(editor::Level::parse(fixed.entries[m]));
        }
        settings = editor::trigger_settings(maps, info, editor::find_trigger_users(maps, info, calls));
    }
    const auto mod = std::filesystem::temp_directory_path() / "crusader_regret_tests_switch";
    std::filesystem::remove_all(mod);
    std::size_t slot = 0;
    std::int32_t sx = 0, sy = 0, sy2 = 0;
    {
        editor::Project project(data, mod);
        slot = project.free_map();
        const editor::Level map1 = project.load_map(1);
        std::int32_t ex = 0, ey = 0;
        for (const editor::LevelItem& i : map1.items) {
            if (i.shape == 0x194 && i.frame == 1 && i.quality_low() == 0x1E) ex = i.x, ey = i.y;
        }
        editor::Level level;
        for (const editor::LevelItem& i : map1.items) {
            const bool start_egg = i.shape == 0x194 && i.frame == 1 && i.quality_low() == 0x1E;
            const bool glob_here = i.shape == 0x10 && (i.x & ~0x1FF) == (ex & ~0x1FF) && (i.y & ~0x1FF) == (ey & ~0x1FF);
            if (start_egg || glob_here) level.items.push_back(i);
        }
        editor::LevelItem sw, wall;
        sw.uid = editor::new_uid();
        sw.shape = 0x061;  // SWITCHEW
        sw.x = sx = ex - 64;
        sw.y = sy = ey;
        sw.quality = 0x41;
        editor::set_trigger_target(sw, 0x565);
        // What it does to the wall: the original maps' most common setting.
        const editor::TriggerSetting* ts = editor::find_trigger_setting(settings, 0x061, 0x565);
        CHECK(ts != nullptr);
        if (ts) editor::apply_trigger_setting(sw, *ts);
        wall.uid = editor::new_uid();
        wall.shape = 0x565;  // EWALLEW
        wall.x = ex + 128;
        wall.y = ey;
        wall.quality = 0x41;
        level.items.push_back(sw);
        level.items.push_back(wall);
        // A second switch fires an NPC that does not appear on its own.
        editor::LevelItem sw2 = sw;
        sw2.uid = editor::new_uid();
        sw2.y = sy2 = ey + 64;
        sw2.quality = 0x42;
        editor::set_trigger_target(sw2, editor::kShapeMonster);
        const editor::TriggerSetting* ms = editor::find_trigger_setting(settings, 0x061, editor::kShapeMonster);
        CHECK(ms != nullptr);
        if (ms) editor::apply_trigger_setting(sw2, *ms);
        auto [place, kind] = editor::make_monster_pair(ex - 160, ey - 160, 0, 4, 0x42);
        editor::MonsterPair npc = editor::read_monster_pair(place, kind);
        npc.on_enter = false;
        editor::write_monster_pair(place, kind, npc);
        level.items.push_back(sw2);
        level.items.push_back(place);
        level.items.push_back(kind);
        project.store_map(slot, level);
        project.save();
    }
    Game game(data, saves_dir(), mod);
    game.set_start(static_cast<int>(slot), 0x1E);
    game.new_game(0);
    for (int f = 0; f < 30; ++f) game.update(kFrameUs);
    World& w = game.world();
    ObjId sw = 0;
    w.for_each([&](const Item& i) {
        if (i.shape == 0x061 && i.x == sx && i.y == sy) sw = i.id;
    });
    CHECK(sw != 0);
    if (!sw) return;
    use_item(w, sw);
    for (int f = 0; f < 300; ++f) game.update(kFrameUs);
    int walls = 0, markers = 0;
    w.for_each([&](const Item& i) {
        walls += i.shape == 0x565 && (i.quality & 0xFF) == 0x41;
        markers += i.shape == 0x476 && (i.quality & 0xFF) == 0x41;
    });
    std::printf("editor switch: %d wall(s), %d marker(s) after use\n", walls, markers);
    CHECK(walls == 0 && markers == 1);
    // The NPC: none on the map before the second switch is used, one after
    // (it soon runs off after the player).
    const auto npcs_by_place = [&] {
        int n = 0;
        w.for_each([&](const Item& i) { n += is_npc_id(i.id) && i.id != 1 && !i.off_map; });
        return n;
    };
    const int before = npcs_by_place();
    ObjId sw2 = 0;
    w.for_each([&](const Item& i) {
        if (i.shape == 0x061 && i.x == sx && i.y == sy2) sw2 = i.id;
    });
    CHECK(sw2 != 0);
    if (sw2) use_item(w, sw2);
    for (int f = 0; f < 300; ++f) game.update(kFrameUs);
    const int after = npcs_by_place();
    std::printf("editor switch: NPCs on the map %d before, %d after use\n", before, after);
    CHECK(before == 0 && after == 1);
    std::filesystem::remove_all(mod);
}

void test_transformers_broken_together(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.set_start(7, 0x1E);
    game.new_game(0);
    game.update(kFrameUs);
    World& w = game.world();
    const auto find = [&w](std::uint16_t shape, std::int32_t x, std::int32_t y) {
        ObjId found = 0;
        w.for_each([&](const Item& i) {
            if (i.shape == shape && i.x == x && i.y == y && !i.parent) found = i.id;
        });
        return found;
    };
    const ObjId a = find(0x1BF, 28463, 30479), b = find(0x1BF, 28671, 30479);
    const ObjId shared = find(0x1C2, 28575, 30447), far = find(0x1C9, 28639, 30591);
    CHECK(a && b && shared && far);
    if (!a || !b || !shared || !far) return;
    apply_damage(game.kernel(), w, game.animations(), a, 1, 0, 200, 2);
    apply_damage(game.kernel(), w, game.animations(), b, 1, 0, 200, 2);
    for (int f = 0; f < 240; ++f) game.update(kFrameUs);
    const bool broken = w.get(a) && w.get(a)->frame == 1 && w.get(b) && w.get(b)->frame == 1;
    // By place: a destroyed item's id is soon another item's.
    const bool shared_stays = find(0x1C2, 28575, 30447) != 0, far_stays = find(0x1C9, 28639, 30591) != 0;
    std::printf("transformers broken together: %s, shared arc %s, far arc %s\n", broken ? "both broken" : "not both",
                shared_stays ? "stays" : "gone", far_stays ? "stays" : "gone");
    CHECK(broken);
    CHECK(!shared_stays && !far_stays);
}

// Scenery debris (GameConfig::debris) with No Regret's data: the
// computer at 12095, 7759 of map 1 (0x3E4, a shape No Remorse had: 2
// whole, 3 broken) bursts into glass, electronics and pieces of its sprite;
// the transformer at 28463, 30479 of map 7 (0x1BF), No Regret's own, into
// pieces of its sprite only.
void test_scenery_debris(const std::filesystem::path& data) {
    using Bit = SceneryDebris::Bit;
    struct Case {
        int map;
        std::uint16_t shape;
        std::int32_t x, y;
    };
    for (const Case& k : {Case{1, 0x3E4, 12095, 7759}, Case{7, 0x1BF, 28463, 30479}}) {
        Game game(data, saves_dir());
        game.config().debris = true;
        game.set_start(k.map, 0x1E);
        game.new_game(0);
        game.update(kFrameUs);
        World& w = game.world();
        ObjId id = 0;
        w.for_each([&](const Item& i) {
            if (i.shape == k.shape && i.x == k.x && i.y == k.y && !i.parent) id = i.id;
        });
        CHECK(id != 0);
        if (!id) continue;
        apply_damage(game.kernel(), w, game.animations(), id, 1, 0, 200, 2);
        for (int f = 0; f < 240; ++f) game.update(kFrameUs);
        std::size_t bits = 0, glass = 0, circuits = 0, flying = 0;
        for (const SceneryDebris::Piece& p : game.scenery_debris().pieces()) {
            if (p.source != k.shape) continue;
            bits += p.bit == Bit::Fragment;
            glass += p.bit == Bit::Glass;
            circuits += p.bit == Bit::Circuit;
            flying += !p.resting;
        }
        std::printf("scenery debris: map %d, 0x%X: %zu pieces of it, %zu glass, %zu circuit boards, %zu still flying\n",
                    k.map, k.shape, bits, glass, circuits, flying);
        CHECK(bits >= 2 && flying == 0);
        if (k.shape == 0x3E4) CHECK(glass == 5 && circuits == 2);
        else CHECK(glass == 0 && circuits == 0);
    }
}

// Port addition (GameConfig::keycard_display): with No Regret's own status bar
// and icons, the keycards owned show right of the bar on a wide screen, above
// the inventory box on a 640 x 480 one; the colours of cards known by their
// numbers only come from the map. CRUSADER_TEST_SHOTS keeps the pictures.
void test_keycard_display(const std::filesystem::path& data) {
    const char* shots = std::getenv("CRUSADER_TEST_SHOTS");
    Game game(data, saves_dir());
    game.config().lighting = false;
    game.set_start(1, 0x1E);
    game.new_game(0);
    for (int f = 0; f < 240; ++f) game.update(kFrameUs);  // the palette faded in
    World& w = game.world();
    w.state.keycards = 0;
    w.state.keycard_frames.fill(0);
    std::array<int, 32> laid{};  // the first card of each number in the map, plus one
    const auto fixed = FlexArchive::open(data / "STATIC" / "FIXED.DAT");
    for (const FixedRecord& r : read_fixed_map(fixed, static_cast<std::size_t>(w.current_map()))) {
        const int card = r.quality & 0xFF;
        if (r.shape != 0x111 || card >= 32) continue;
        w.state.keycards |= std::uint32_t{1} << card;
        if (!laid[static_cast<std::size_t>(card)]) laid[static_cast<std::size_t>(card)] = r.frame + 1;
    }
    CHECK(w.state.keycards != 0);
    w.state.status_bar_visible = true;
    for (const int width : {640, 854, 1280}) {
        const int height = width == 1280 ? 720 : 480;
        Surface8 without(width, height), with(width, height);
        game.config().keycard_display = false;
        game.render(without);
        game.config().keycard_display = true;
        game.render(with);
        const auto box = game.status_bar().draw_keycards(without, w);
        CHECK(box.x1 > box.x0 && box.x0 >= 0 && box.x1 < width && box.y1 < height);
        CHECK((box.x0 > (width - Game::kScreenWidth) / 2 + game.status_bar().box(4).x1) == (width > 640));
        // The box is all that the option changes.
        CHECK(with.pixels == without.pixels);
        if (shots) {
            write_png(std::filesystem::path(shots) / ("regret-keycards-" + std::to_string(width) + ".png"), with,
                      game.palette());
        }
    }
    for (std::size_t card = 0; card < laid.size(); ++card) CHECK(w.state.keycard_frames[card] == laid[card]);
}

// The Christmas mode (christmas_trees.hpp): on No Regret's maps too, little
// trees stand on the desks and tables (the same shapes as No Remorse's),
// one in two, on the top, and show there. Maps 1 and 2, the camera on the
// piece of furniture with the most others round it.
void test_christmas_trees(const std::filesystem::path& data) {
    int trees_total = 0, furniture_total = 0;
    double best_seen = 0;
    for (const int map : {1, 2}) {
        Game game(data, saves_dir());
        game.set_christmas(true);
        game.config().christmas = true;
        game.config().lighting = false;
        game.set_start(map, 0x1E);
        game.new_game(0);
        for (int f = 0; f < 240; ++f) game.update(kFrameUs);  // the palette faded in
        World& w = game.world();
        std::vector<const Item*> pieces;
        w.for_each([&](const Item& item) {
            if (!item.parent && !item.off_map && ChristmasTrees::is_furniture(item.shape, item.frame))
                pieces.push_back(&item);
        });
        const Item* busiest = nullptr;
        std::size_t most = 0;
        for (const Item* a : pieces) {
            const auto n = static_cast<std::size_t>(std::count_if(pieces.begin(), pieces.end(), [&](const Item* b) {
                return std::abs(a->x - b->x) + std::abs(a->y - b->y) < 400 && std::abs(a->z - b->z) < 8;
            }));
            if (n > most) most = n, busiest = a;
        }
        CHECK(busiest != nullptr);
        if (!busiest) continue;
        w.set_camera(busiest->x, busiest->y, busiest->z);
        Surface8 screen(Game::kScreenWidth, Game::kScreenHeight);
        game.render(screen);
        const std::vector<ChristmasTrees::Tree>& trees = game.christmas_trees().trees();
        ChristmasTrees art;
        double seen = 0;
        for (const ChristmasTrees::Tree& t : trees) {
            const Item* host = w.get(t.host);
            CHECK(host && ChristmasTrees::is_furniture(host->shape, host->frame));
            const ShapeFrame& f =
                art.frame(t.variant, ChristmasTrees::twinkle(t, game.kernel().ticks()), w.state.game_palette);
            const int sx = ((t.x - t.y) >> 2) - w.state.view_left, sy = ((t.x + t.y) >> 3) - t.z - w.state.view_top;
            int opaque = 0, same = 0;
            for (int y = 0; y < f.height; ++y)
                for (int x = 0; x < f.width; ++x) {
                    const int c = f.pixel(x, y), px = sx - f.xoff + x, py = sy - f.yoff + y;
                    if (c < 0 || px < 0 || py < 0 || px >= screen.width || py >= screen.height) continue;
                    ++opaque;
                    same += screen.pixels[static_cast<std::size_t>(py) * screen.width + px] == c;
                }
            if (opaque > f.width * f.height / 3) seen = std::max(seen, double(same) / opaque);
        }
        std::printf("christmas trees: map %d, %zu pieces of furniture, %zu round the camera, %zu trees, seen %.0f%%\n",
                    map, pieces.size(), most, trees.size(), seen * 100);
        trees_total += static_cast<int>(trees.size());
        furniture_total += static_cast<int>(most);
        best_seen = std::max(best_seen, seen);
        char name[32];
        std::snprintf(name, sizeof name, "christmas_trees_%d.png", map);
        shot_surface(screen, game.palette(), name);
    }
    CHECK(trees_total >= 2);
    CHECK(best_seen > 0.9);
}

// Port lighting (smoke): No Regret's own machines smoulder once broken, its
// gas tanks leak. On map 1, the machine BMPC at 41182, 57022 (0x18C: 0 whole,
// 1 broken) and the computer at 24190, 15518 (0x3E4: 2 whole, 3 broken)
// give off a wisp (puffs of size 9); on map 3, the tank at 47038, 9918 (0x520:
// 1 whole, 2 broken) steam (size 7).
void test_regret_machines_smoulder(const std::filesystem::path& data) {
    struct Machine {
        std::size_t map;
        std::uint16_t shape;
        std::int32_t x, y;
        std::uint16_t broken;
        float puff;
    };
    const Machine machines[] = {
        {1, 0x18C, 41182, 57022, 1, 9}, {1, 0x3E4, 24190, 15518, 3, 9}, {3, 0x520, 47038, 9918, 2, 7}};
    for (const Machine& k : machines) {
        LitMap m(data, k.map);
        const ObjId id = m.find(k.shape, k.x, k.y);
        CHECK(id != 0);
        if (!id) continue;
        m.lights_of(id, 120);
        const int whole = puffs_of_size(m, k.puff);
        m.w.get(id)->frame = k.broken;
        m.lights_of(id, 120);
        const int broken = puffs_of_size(m, k.puff);
        std::printf("machine 0x%X: %d puffs whole, %d broken\n", k.shape, whole, broken);
        CHECK(whole == 0 && broken >= 2);
    }
}

// Port lighting (smoke): pierced pipes leak steam (puffs of size 7), whole
// ones do not: on map 1, the pierced pipe at 28894, 12574 (0x51, frame 1)
// of a row of them, then the same row mended (frame 0).
void test_pierced_pipes_leak(const std::filesystem::path& data) {
    LitMap m(data, 1);
    const ObjId pipe = m.find(0x051, 28894, 12574);
    CHECK(pipe != 0);
    if (!pipe) return;
    m.lights_of(pipe, 120);
    const int pierced = puffs_of_size(m, 7);
    std::vector<ObjId> row;
    m.w.for_each([&](const Item& i) {
        if ((i.shape == 0x051 || i.shape == 0x03D) && world_from_usecode(i.x) == 28894 && i.frame == 1)
            row.push_back(i.id);
    });
    for (ObjId id : row) m.w.get(id)->frame = 0;
    m.lights_of(pipe, 120);
    const int mended = puffs_of_size(m, 7);
    std::printf("pipes: %d puffs of steam pierced, %d mended\n", pierced, mended);
    CHECK(pierced >= 2 && mended < pierced);
}

// Port lighting (smoke): a pierced pipe by one of the game's jets of steam
// does not leak, the jet's sprite is its steam (shut with its valve): on map
// 3, the pipe at 6270, 15198 (0x54, frame 1) by the jet STEAM2 (0x511) at
// 6494, 15262; on map 8, the pipe at 26718, 38814 (0x3D, frame 1) by a shut
// one (the marker 0x3A9). Moved away, the pipes leak (puffs of size 7).
void test_valve_steam_not_doubled(const std::filesystem::path& data) {
    struct Leak {
        std::size_t map;
        std::uint16_t pipe;
        std::int32_t x, y;
        std::uint16_t jet;
        std::int32_t jx, jy;
    };
    const Leak leaks[] = {{3, 0x054, 6270, 15198, 0x511, 6494, 15262}, {8, 0x03D, 26718, 38814, 0x3A9, 26942, 38702}};
    for (const Leak& k : leaks) {
        LitMap m(data, k.map);
        const ObjId pipe = m.find(k.pipe, k.x, k.y), jet = m.find(k.jet, k.jx, k.jy);
        CHECK(pipe != 0 && jet != 0);
        if (!pipe || !jet) continue;
        const auto near = [&] {
            int n = 0;
            for (const PuffState& p : m.lighting.puffs_shown())
                n += p.feature == 7 && std::abs(p.centre.x - float(k.x)) < 400 && std::abs(p.centre.y - float(k.y)) < 400;
            return n;
        };
        m.lights_of(pipe, 120);
        const int by_jet = near();
        m.w.get(jet)->x += 3000;
        m.lights_of(pipe, 120);
        const int alone = near();
        std::printf("pipe 0x%X by jet 0x%X: %d puffs of steam, %d without the jet\n", k.pipe, k.jet, by_jet, alone);
        CHECK(by_jet == 0 && alone >= 2);
    }
}

// Port addition, the controller: running one way, the aim stick swung behind
// him, the left stick still held the same way. The gamepad then sends the
// strafe away from the aim (Alt + down, a step back), relative to the aim; a
// step goes by his own direction. No Regret cuts the step a held key repeats
// into and plays it again at once (1148:1A03), so he stayed busy, never
// turned to the aim, and backed towards it facing away from it, against the
// stick. The aim turns the steps as they go (aim_mode.cpp, aim_at_angle).
// The arrival of a new game leaves him running south-west (direction 8,
// keypad 1), free a few seconds before the next scene.
void test_aim_behind_while_running(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.new_game(0);
    World& w = game.world();
    // The arrival: held in stasis from the first second, running in.
    for (int i = 0; i < 300 && !w.state.avatar_in_stasis; ++i) game.update(kFrameUs);
    for (int i = 0; i < 600 && (w.state.avatar_in_stasis || actor_busy(game.kernel(), 1)); ++i) game.update(kFrameUs);
    CHECK(!w.state.avatar_in_stasis && (w.npc_direction(1) & 0xF) == 8);
    // The weapon drawn (action 7, the fire key's).
    do_anim(game.kernel(), w, game.animations(), 1, 7, kDirCurrent);
    for (int i = 0; i < 120 && actor_busy(game.kernel(), 1); ++i) game.update(kFrameUs);
    CHECK(game.weapon_out());
    // Running on the way he came (keypad 1 with Shift).
    constexpr std::uint8_t kKeypad1 = 0x4F, kDown = 0x50, kShift = 0x2A, kAltKey = 0x38;
    game.key(kShift, false, true, kLeftShift);
    game.key(kKeypad1, false, true, kLeftShift);
    for (int i = 0; i < 30; ++i) game.update(kFrameUs);
    const int run_dir = w.npc_direction(1) & 0xF;
    const std::int32_t x0 = w.get(1)->x, y0 = w.get(1)->y;
    // The aim swung behind him, and the stick's move becomes the step back.
    // Direction 0, one step (0, -1) on the ground, shows as (1, -1/2) on
    // screen: 26.6 degrees.
    game.set_aim_stick(true, 27);
    const std::uint16_t alt = kLeftShift | kLeftAlt | kAlt;
    game.key(kKeypad1, false, false, kLeftShift);
    game.key(kAltKey, false, true, alt);
    game.key(kDown, true, true, alt);
    for (int i = 0; i < 300; ++i) game.update(kFrameUs);
    const std::int32_t dx = w.get(1)->x - x0, dy = w.get(1)->y - y0;
    const int dir = w.npc_direction(1) & 0xF;
    std::printf("aim behind a run (direction %d): faces %d, moved (%d, %d)\n", run_dir, dir, dx, dy);
    CHECK(run_dir == 8);
    CHECK(dir == ((run_dir + 8) & 0xF));
    // Still going the way the stick points, the way he ran.
    CHECK(static_cast<std::int64_t>(dx) * kDirectionDx[run_dir] + static_cast<std::int64_t>(dy) * kDirectionDy[run_dir] > 0);
    game.key(kDown, true, false, alt);
    game.key(kAltKey, false, false, kLeftShift);
    game.key(kShift, false, false, 0);
    game.set_aim_stick(false, 0);
    CHECK(game.machine().faults().empty());
}

// Port addition, the cheat "loot from remains" (death_loot.hpp, GitHub
// issue #2): the humans of the first map's fast area burnt by plasma (fire
// type 6, shape 0x58F). NPCDEATH makes them no body, so BOOTY gives them no
// loot. With the cheat, at the end of each death BOOTY's function 0x20 draws
// the loot of the shape the NPC had alive, into a box that is no body, and
// all of it drops on the floor beside the NPC. What BOOTY draws is random
// (often nothing at this difficulty): the test adds a clip to each box.
void test_remains_loot(const std::filesystem::path& data) {
    for (const bool cheat : {false, true}) {
        Game game(data, saves_dir());
        game.config().remains_loot = cheat;
        game.new_game(0);
        for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
        game.update(kFrameUs);
        World& w = game.world();
        CHECK(w.remains_loot() == cheat);

        std::vector<std::uint16_t> called_with;  // the NPC's shape during each call
        std::vector<ObjId> boxed;                // what the boxes held
        WorldHooks hooks = w.hooks();
        hooks.call_class_event = [&w, call = hooks.call_class_event, &called_with, &boxed](
                                     std::string_view name, std::uint16_t event, ObjId npc,
                                     std::span<const std::uint8_t> args) {
            CHECK(name == "BOOTY" && event == 0x20 && args.size() == 2);
            const bool ok = call(name, event, npc, args);
            called_with.push_back(w.get(npc)->shape);
            const auto box = static_cast<ObjId>(args[0] | args[1] << 8);
            if (w.create(0x55F, 0)) w.pop_to_container(box);
            for (ObjId id : w.get(box)->contents) boxed.push_back(id);
            return ok;
        };
        w.set_hooks(hooks);

        std::vector<std::uint16_t> alive;
        std::vector<World::Point> burnt;
        for (ObjId id = 2; id < 256; ++id) {
            const Item* npc = w.get(id);
            if (!npc || npc->off_map || !(npc->flags & kItemFastArea) || w.is_dead(id) ||
                !takes_full_bullet_damage(w, npc->shape))
                continue;
            const std::uint16_t shape = npc->shape;
            apply_damage(game.kernel(), w, game.animations(), id, 1, 0, 250, 6, nullptr);
            npc = w.get(id);
            if (!npc || npc->shape != 0x58F) continue;
            alive.push_back(shape);
            burnt.push_back({npc->x, npc->y, npc->z});
        }
        CHECK(burnt.size() == 2);
        CHECK(w.death_loot().size() == (cheat ? burnt.size() : 0));
        // The loot drops at the end of the death animations.
        for (int i = 0; i < 600; ++i) game.update(kFrameUs);
        std::printf("remains loot (cheat %s): %zu burnt, %zu items dropped\n", cheat ? "on" : "off", burnt.size(),
                    boxed.size());
        CHECK(called_with == (cheat ? alive : std::vector<std::uint16_t>{}));
        CHECK(boxed.size() >= (cheat ? burnt.size() : 0));
        for (ObjId id : boxed) {
            const Item* item = w.get(id);
            bool near = false;
            for (const World::Point& at : burnt)
                near = near || (item && std::abs(item->x - at.x) <= 96 && std::abs(item->y - at.y) <= 96);
            CHECK(item && item->parent == 0 && !(item->flags & kItemEthereal) && near);
        }
        CHECK(w.death_loot().empty());
        CHECK(w.pending_count() == 0);
        CHECK(game.machine().faults().empty());
    }
}

// The hack mover (H, GitHub issue #22 of No Remorse): LOOSECANNON16 allows
// it (DS:84D4) and H (1008:1565) turns it on; the left button then drags the
// item under the cursor (world_mouse.hpp).
void test_hack_mover(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.new_game(0);
    World& w = game.world();
    auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i) game.update(kFrameUs);
    };
    for (int i = 0; i < 300 && !w.state.avatar_in_stasis; ++i) run(1);
    for (int i = 0; i < 600 && (w.state.avatar_in_stasis || actor_busy(game.kernel(), 1)); ++i) run(1);
    Surface8 screen(640, 480);
    game.render(screen);
    const auto press = [&](std::uint8_t scancode, std::uint8_t ascii) {
        game.key(scancode, false, true, 0, ascii);
        game.key(scancode, false, false, 0, ascii);
        run(1);
    };
    const GameState::Cheats& c = w.state.cheats;
    press(0x23, 'h');  // no cheats: nothing
    CHECK(!c.hack_mover && !game.message());
    static constexpr std::uint8_t kLooseCannon[] = {0x26, 0x18, 0x18, 0x1F, 0x12, 0x2E, 0x1E,
                                                    0x31, 0x31, 0x18, 0x31, 0x02, 0x07};
    for (const std::uint8_t s : kLooseCannon) press(s, 0);
    CHECK(c.enabled && c.hack_mover_allowed && game.message());
    press(0x1C, 0x0D);  // the message closed
    if (w.state.selection.active) press(0x01, 0x1B);  // started by the S of the code
    press(0x23, 'h');
    CHECK(c.hack_mover && game.message() && game.message()->text() == "HACK MOVER ON");
    press(0x1C, 0x0D);
    CHECK(game.cursor().visible() && game.cursor().frame() == MouseCursor::kArrow);

    // A loose item that falls, drawn on top at a point of the screen.
    const GameState& s = w.state;
    const auto list = build_display_list(w, game.shapes(), View{s.view_left, s.view_top}, s.screen_right + 1,
                                         s.screen_bottom + 1);
    ObjId id = 0;
    int mx = 0, my = 0;
    for (std::size_t i = list.size(); i-- > 0 && id == 0;) {
        const Item& item = *list[i].item;
        const ShapeInfo* info = w.shape_info(item.shape);
        if (item.id < 256 || !info || info->is(ShapeInfo::kFixed) || info->weight == 0 || info->family == 2 ||
            info->family == 9) {
            continue;
        }
        for (int y = std::max(list[i].top, 60); y < std::min(list[i].bottom, 380) && id == 0; ++y) {
            for (int x = std::max(list[i].left, 60); x < std::min(list[i].right, 580) && id == 0; ++x) {
                const auto hits = pick(list, x, y);
                if (!hits.empty() && hits.back() == i) {
                    id = item.id;
                    mx = x;
                    my = y;
                }
            }
        }
    }
    CHECK(id != 0);
    if (id == 0) return;
    const Item* item = w.get(id);
    std::printf("hack mover: item %d shape 0x%X at (%d, %d, %d), mouse (%d, %d)\n", id, item->shape, item->x, item->y,
                item->z, mx, my);
    const int dir = w.npc_direction(1);
    game.mouse_move(mx, my);
    run(1);
    CHECK(game.cursor().x() == mx && game.cursor().y() == my && w.npc_direction(1) == dir);
    game.mouse_button(1, true, mx, my);
    run(MouseQueue::kClickDelay + 1);
    CHECK(game.world_mouse().dragging() && game.world_mouse().held() == id);
    int moves = 0;
    for (const auto [dx, dy] : {std::pair{16, 8}, std::pair{-16, 8}, std::pair{16, -8}, std::pair{-16, -8}}) {
        const std::int32_t x0 = item->x, y0 = item->y, z0 = item->z;
        mx += dx;
        my += dy;
        game.mouse_move(mx, my);
        run(1);
        std::printf("hack mover: mouse (%d, %d), item (%d, %d, %d) -> (%d, %d, %d)\n", mx, my, x0, y0, z0, item->x,
                    item->y, item->z);
        if (item->x == x0 && item->y == y0 && item->z == z0) continue;
        ++moves;
        if (item->z == z0) {
            CHECK(std::abs(item->x - x0 - (dx + 2 * dy)) <= 1 && std::abs(item->y - y0 - (2 * dy - dx)) <= 1);
        }
    }
    CHECK(moves > 0 && w.cells_consistent());
    game.mouse_button(1, false, mx, my);
    run(1);
    CHECK(!game.world_mouse().dragging() && w.pending_count() == 0);
    press(0x23, 'h');
    CHECK(!c.hack_mover && game.message() && game.message()->text() == "HACK MOVER OFF");
    press(0x1C, 0x0D);
    CHECK(!game.cursor().visible());
    CHECK(game.machine().faults().empty());
}

// Game_start (1030:032D): ORIGIN and ANIM01, then the menu with its palette
// (MISC.PAL), not the black the movies leave nor the game's cycling colours.
// The voice naming the menu (13B8:0000) waits for the movies to end.
void test_start_up(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.start_up();
    CHECK(game.menu() != nullptr && game.in_movie());
    CHECK(game.audio() && !game.audio()->is_sfx_playing(MainMenu::kRegretSound));
    for (int m = 0; game.in_movie() && m < 4; ++m) {
        game.key(0x01, false, true, 0, 0x1B);
        for (int i = 0; game.in_movie() && i < 200; ++i) game.update(kFrameUs);
        game.key(0x01, false, false, 0);
    }
    CHECK(!game.in_movie());
    CHECK(game.audio() && game.audio()->is_sfx_playing(MainMenu::kRegretSound));
    for (int i = 0; i < 300; ++i) game.update(kFrameUs);
    shot(game, "start_up_menu.png");
    CHECK(game.menu() != nullptr);
    CHECK(game.palette() == Palette::load(data / "STATIC/MISC.PAL"));
}

// The load / save screen (13C0:000E, 13C0:0C02): LOAD.BMP / SAVE.BMP with
// their palette (entries 0 and 255 black), slots at (164, 110 + 27 i), the
// selected one outlined in 0x6F, the others in 0xFD.
void test_load_screen(const std::filesystem::path& data) {
    set_regret_data(true);
    const auto flex = FlexArchive::open(data / "STATIC/GUMPS.FLX");
    ShapeCache gumps(flex, ShapeLayout::Flat2D);
    const auto fonts = FontSet::load(data / "STATIC/FONTS.FLX");
    const auto pictures = LoadScreen::Pictures::load(DataFiles(data));
    CHECK(pictures.pages[0] && pictures.pages[1]);
    LoadScreen::Names names{};
    names[1] = "TEST";
    int selected = 1;
    LoadScreen load(gumps, fonts, names, selected, LoadScreen::Mode::kLoad, &pictures);
    const Palette* p = load.palette();
    CHECK(p != nullptr && p == &pictures.pages[1]->palette);
    CHECK(p->colors[0].r == 0 && p->colors[0].b == 0 && p->colors[255].g == 0);
    CHECK(load.slot_rect(0).x0 == 164 && load.slot_rect(0).y0 == 110 && load.slot_rect(2).y0 == 164);
    Surface8 screen(640, 480);
    load.draw(screen);
    shot_surface(screen, *p, "load_screen.png");
    CHECK(screen.row(110)[164] == LoadScreen::kRegretSlotColour);
    CHECK(screen.row(137)[164] == LoadScreen::kRegretSelectedColour);
    LoadScreen save(gumps, fonts, names, selected, LoadScreen::Mode::kSave, &pictures);
    CHECK(save.palette() == &pictures.pages[0]->palette);
    // The proposed save name (--auto-save-names, PortMaster): A on a slot
    // edits the date, every character drawn by the slots' font.
    save.set_auto_name([] { return std::string("12/11/2026 14:32"); });
    save.key(gump_key::kEnter);
    CHECK(save.editing() && save.name() == "12/11/2026 14:32");
    const TextWriter writer(fonts, LoadScreen::kFont);
    for (char c : std::string("0123456789/: ")) CHECK(writer.char_width(static_cast<unsigned char>(c)) > 0);
    save.key(gump_key::kEnter);
    CHECK(save.result() == 1 && save.slot() == 1 && save.name() == "12/11/2026 14:32");
}

// The help (1008:3906, 3B08, 3D42): HELP1.BMP .. HELP5.BMP, no buttons, the
// opening sound 0x1A3; any key but Escape turns the page, 5 back to 0.
void test_help_screen(const std::filesystem::path& data) {
    set_regret_data(true);
    const auto flex = FlexArchive::open(data / "STATIC/GUMPS.FLX");
    ShapeCache gumps(flex, ShapeLayout::Flat2D);
    const auto pictures = HelpScreen::Pictures::load(DataFiles(data));
    for (const auto& page : pictures.pages) CHECK(page && page->picture.width == 640 && page->picture.height == 480);
    std::vector<int> sounds;
    HelpScreen help(gumps, pictures, [](int) { return 0; }, [&sounds](int sfx) { sounds.push_back(sfx); });
    CHECK(help.buttons().empty() && sounds == std::vector<int>{HelpScreen::kRegretOpenSound});
    CHECK(help.page() == 0 && help.palette() == &pictures.pages[0]->palette);
    Surface8 screen(640, 480);
    help.draw(screen);
    shot_surface(screen, *help.palette(), "help_screen.png");
    for (int i = 1; i < 5; ++i) help.key('a');
    CHECK(help.page() == 4 && help.palette() == &pictures.pages[4]->palette);
    help.key(gump_key::kRight);
    CHECK(help.page() == 0 && !help.closed());
    help.key(gump_key::kEscape);
    CHECK(help.closed());
}

// The voice naming the screens: 0x1A1 when the menu opens (13B8:0000) and when
// the options screen closes (13B8:08A8), 0x1A2 when it opens (13B8:0F53).
void test_menu_voices(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    Audio* audio = game.audio();
    CHECK(audio != nullptr);
    if (!audio) return;
    CHECK(audio->flex().sample(MainMenu::kRegretSound) && audio->flex().sample(OptionsScreen::kRegretOpenSound));
    std::printf("menu voices: %s, %s\n", audio->flex().name(MainMenu::kRegretSound).c_str(),
                audio->flex().name(OptionsScreen::kRegretOpenSound).c_str());
    game.open_menu();
    CHECK(audio->is_sfx_playing(MainMenu::kRegretSound));
    audio->stop_all();
    game.key(0x4D, true, true, 0);  // right to "options", Enter
    game.key(0x4D, true, false, 0);
    game.key(0x1C, false, true, 0, 0x0D);
    game.key(0x1C, false, false, 0);
    CHECK(game.menu() && game.menu()->options());
    CHECK(audio->is_sfx_playing(OptionsScreen::kRegretOpenSound));
    audio->stop_all();
    // Port addition: "Enhancements menu" (regret_voices.hpp), about 1.48 s, when
    // its window opens (the button left of "quit").
    const auto enh = audio->flex().sample(audio->enhancements_voice);
    CHECK(audio->enhancements_voice != 0 && enh && enh->rate == kRegretVoiceRate);
    if (enh) {
        std::uint32_t fnv = 0x811C9DC5;
        for (const std::int8_t s : enh->pcm) fnv = (fnv ^ static_cast<std::uint8_t>(s)) * 0x01000193;
        std::printf("enhancements voice: %zu samples, fnv %08X\n", enh->pcm.size(), static_cast<unsigned>(fnv));
        CHECK(enh->pcm.size() > 16100 && enh->pcm.size() < 16600);
    }
    game.mouse_move(440, 330);
    game.mouse_button(1, true, 440, 330);
    game.mouse_button(1, false, 440, 330);
    CHECK(audio->is_sfx_playing(audio->enhancements_voice));
    audio->stop_all();
    for (int i = 0; i < 2; ++i) {  // the window ("Options menu" again), then the options screen
        game.key(0x01, false, true, 0, 0x1B);
        game.key(0x01, false, false, 0);
        if (i == 0) {
            CHECK(game.menu() && game.menu()->options() && !game.menu()->options()->enhancements());
            CHECK(audio->is_sfx_playing(OptionsScreen::kRegretOpenSound));
            audio->stop_all();
        }
    }
    CHECK(game.menu() && !game.menu()->options());
    CHECK(audio->is_sfx_playing(MainMenu::kRegretSound));
}

// The German data has its own voice: no "Enhancements" cut from it.
void test_no_enhancements_voice_in_german(const std::filesystem::path& data) {
    const std::filesystem::path de = data.parent_path() / "data_de" / "SOUND" / "SOUND.FLX";
    if (!std::filesystem::exists(de)) return;
    CHECK(enhancements_voice_pcm(SoundFlex::open(de)).empty());
}

// The online part of the main menu in every language: the NEWS button holds
// its word, the update button its own, left of it in the black band above
// the picture, the update window holds its lines and its buttons, each
// button its name.
struct StubOnline : MenuOnline {
    bool ask() const override { return false; }
    void answer(bool) override {}
    std::string new_version() const override { return "1.44.0"; }
    void open_release() override {}
    bool can_install() override { return true; }
    void install() override {}
    void cancel_install() override {}
    UpdateStatus install_status() const override { return {}; }
    void restart() override {}
    const std::vector<NewsItem>& news() const override { return news_; }
    NewsRead news_read() const override { return {}; }
    void mark_news_read() override {}
    std::vector<NewsItem> news_;
};

void test_online_texts_fit(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.config().check_updates = game.config().check_news = 1;
    game.set_port_version("v1.43.0");
    game.enable_online(
        [](const std::string& url) -> std::optional<std::string> {
            if (url == kLatestReleaseUrl) return R"({"tag_name": "v1.44.0", "html_url": "https://example.org/r"})";
            // Kept on well after its date: the test runs on the real clock.
            return R"({"news": [{"date": "2026-11-01T00:00:00Z", "expires": "2100-01-01T00:00:00Z", "title": "News"}]})";
        },
        [](const std::string&) {}, true);
    game.open_menu();
    const MainMenu* m = game.menu();
    CHECK(m && m->has_news());
    if (!m) return;
    const FontSet& fonts = game.fonts();
    // The width of a text in the language in use ("%s": the version).
    const auto width = [&](const std::string& english) {
        char text[160];
        std::snprintf(text, sizeof text, tr(english.c_str()), "1.44.0");
        return TextWriter(fonts, UpdateDialog::kFont).measure(text).width;
    };
    StubOnline online;
    for (const char* language : {"en", "fr", "de"}) {
        select_language(language);
        std::printf("online texts: %s\n", language);
        const MainMenu::Rect news = m->button(MainMenu::kNews);
        CHECK(news.x1 - news.x0 + 1 >= width("NEWS") + 30 && news.x0 > 320);
        // The update button left of it, in the black band above the picture
        // (from y 75).
        const MainMenu::Rect update = m->button(MainMenu::kUpdate);
        CHECK(update.x1 - update.x0 + 1 >= width("UPDATE TO %s") + 30 && update.x0 >= 10 && update.x1 < news.x0 &&
              update.y1 < 75);
        Surface8 screen(Game::kScreenWidth, Game::kScreenHeight);
        game.render(screen);
        shot_surface(screen, game.palette(), (std::string("online_menu_") + language + ".png").c_str());

        char title[160];
        std::snprintf(title, sizeof title, tr("UPDATE TO %s"), "1.44.0");
        UpdateDialog dialog(fonts, online, title);
        const int inner = UpdateDialog::kWindowX1 - UpdateDialog::kWindowX0 + 1 - 2 * 12;
        for (const char* text : {"UPDATE TO %s", "INSTALL IT NOW?", "THE GAME RESTARTS AFTERWARDS", "DOWNLOADING...",
                                 "RESTARTING...", "INSTALLING...", "UPDATE FAILED", "THE DOWNLOAD FAILED",
                                 "THE DOWNLOAD IS CORRUPTED", "NO PACKAGE FOR THIS SYSTEM", "THE INSTALLATION FAILED"}) {
            if (width(text) > inner) std::printf("  too wide: %s\n", tr(text));
            CHECK(width(text) <= inner);
        }
        // The ask step has the most buttons (INSTALL, WEB PAGE, LATER).
        const int count = static_cast<int>(dialog.buttons().size());
        CHECK(count == 3);
        CHECK(dialog.button(0).x0 > UpdateDialog::kWindowX0 + 6 &&
              dialog.button(count - 1).x1 < UpdateDialog::kWindowX1 - 6);
        for (int i = 0; i < count; ++i) {
            const UpdateDialog::Rect r = dialog.button(i);
            CHECK(r.x1 - r.x0 + 1 >= width(dialog.button_label(dialog.buttons()[static_cast<std::size_t>(i)])) + 20);
            if (i > 0) CHECK(r.x0 > dialog.button(i - 1).x1);
        }
        Surface8 window(Game::kScreenWidth, Game::kScreenHeight);
        game.render(window);
        dialog.draw(window);
        shot_surface(window, game.palette(), (std::string("online_update_") + language + ".png").c_str());
    }
    select_language("");
}

// No Remorse issue #66: F6's question, "load autosave", in No Regret's window:
// the picture's words painted out, the port's in their place, within the
// screen. SHOTS=<folder>: a picture of each language.
void test_autosave_question(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    for (const char* language : {"en", "fr", "de"}) {
        select_language(language);
        ShapeDialog question = ShapeDialog::question(game.gumps(), ShapeDialog::kQuickLoadQuestion);
        question.set_caption(game.fonts(), tr("LOAD AUTOSAVE?"));
        CHECK(!question.caption().empty() && static_cast<int>(question.caption().size()) <= ShapeDialog::caption_lines());
        for (const std::string& line : question.caption())
            CHECK(TextWriter(game.fonts(), ShapeDialog::kCaptionFont).measure(line).width <= ShapeDialog::caption_width());
        Surface8 screen(Game::kScreenWidth, Game::kScreenHeight);
        question.draw(screen);
        if (const char* shots = std::getenv("SHOTS")) {
            write_png(std::filesystem::path(shots) / ("regret-" + std::string(language) + ".png"), screen,
                      Palette::load(data / "STATIC/GAMEPAL.PAL"));
        }
        const ShapeButton::Rect r = question.rect();
        int white = 0, other = 0;
        for (int y = r.y0 + 29; y < r.y0 + 76; ++y) {
            for (int x = r.x0 + 27; x < r.x0 + 144; ++x) {
                const int colour = screen.row(y)[x];
                if (colour == 16) ++white;
                else if (colour != 228 && colour != 240 && (colour < 242 || colour > 246)) ++other;
            }
        }
        CHECK(white > 300 && other == 0);
    }
    select_language("");
}

// Port addition: in every language, the texts of the port's menus fit where
// they are drawn: the enhancements window (every page, every value an option
// can show, the notes under it), the controller screen, the hints of the
// keyboard and controller screens, the online question the news window. A text too wide is printed with its width.
void test_menu_texts_fit(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    const FontSet& fonts = game.fonts();
    const auto width = [&](int font, const std::string& text) { return TextWriter(fonts, font).measure(text).width; };
    const auto fits = [&](const char* where, int font, const std::string& text, int room) {
        const int w = width(font, text);
        if (w > room) std::printf("  too wide (%s, %s): \"%s\" %d > %d\n", selected_language().id.c_str(), where, text.c_str(), w, room);
        CHECK(w <= room);
    };
    using E = EnhancementsScreen::Entry;
    GameConfig config;
    int pad_focus = 0;
    const EnhancementsScreen enh(fonts, config, pad_focus);
    const EnhancementsScreen::Rect row = enh.row_rect(0);
    const int row_width = row.x1 - row.x0 + 1;
    constexpr int kFont = EnhancementsScreen::kFont;
    for (const char* language : {"en", "fr", "de"}) {
        select_language(language);
        // The enhancements window: a row that opens something, its name
        // centred with a margin; an option, its name and its widest value
        // apart, 18 pixels from the ends and 12 between them.
        for (int e = 0; e <= static_cast<int>(E::Back); ++e) {
            const E entry = static_cast<E>(e);
            const std::string name = EnhancementsScreen::option_name(entry);
            const bool button = entry <= E::Bonus || entry == E::Keyboard || entry == E::Pad || entry == E::Back;
            if (button) {
                fits("enhancements row", kFont, name, row_width - 2 * 12);
                // A page's title, with the "+" icon (14 pixels and a gap of 8).
                if (entry <= E::Bonus) fits("enhancements title", kFont, name, row_width - 22);
                continue;
            }
            std::vector<std::string> values = {tr("ON"), tr("OFF")};
            switch (entry) {
            case E::Blood: values.push_back(tr("GORE")); break;
            case E::VibrationIntensity:
            case E::Ambient:
            case E::VoxelSilencer: values.push_back("100%"); break;
            case E::Native: values.push_back("16:9"); break;
            case E::Zoom: values = {tr("AUTO"), "x1.5"}; break;
            case E::FrameRate: values = {tr("MAX"), "60"}; break;
            case E::LightingQuality: values = {tr("LOW"), tr("MEDIUM"), tr("HIGH")}; break;
            case E::LaserColour: values = {tr("RED"), tr("GREEN"), tr("BLUE")}; break;
            case E::Language:
                values = {tr("AUTO")};
                for (const LanguageChoice& choice : language_choices())
                    if (!choice.id.empty()) values.push_back(choice.name);
                break;
            default: break;
            }
            int widest = 0;
            std::string value;
            for (const std::string& v : values) {
                if (width(kFont, v) > widest) widest = width(kFont, v), value = v;
            }
            fits("enhancements option", kFont, name + " / " + value, row_width - 2 * 18 - 12 - widest + width(kFont, " / " + value));
        }
        fits("enhancements", kFont, tr("ENHANCEMENTS"), row_width - 22);
        // The notes under the window, centred on the screen.
        for (const char* note : {"RESTART TO LOAD ITS GAME FILES", "GENERATING THE VOXEL MODEL", "VOXEL MODEL GENERATION FAILED",
                                 "GAMEPAD RECOMMENDED", "GENERATED ON FIRST USE", "360 DEGREE MOVEMENT AND WALL SLIDING",
                                 "SOFTENS THE HIGH FREQUENCIES"})
            fits("enhancements note", kFont, tr(note), Game::kScreenWidth - 2 * 20);

        // The controller screen: names left of the values' column, values in it.
        GamepadScreen pad(fonts, config, pad_focus);
        const GamepadScreen::Rect pad_row = pad.row_rect(0), pad_value = pad.value_rect(0);
        const int label_room = pad_value.x0 - pad_row.x0 - 8 - 4, value_room = pad_value.x1 - pad_value.x0 - 8 - 4;
        for (int r = 0; r < GamepadScreen::kActionRows; ++r)
            fits("controller action", GamepadScreen::kFont, tr(kPadActions[static_cast<std::size_t>(GamepadScreen::action_of(r))].label), label_room);
        for (const char* label : {"AIM SPEED", "DEAD ZONE"})
            fits("controller row", GamepadScreen::kFont, tr(label), label_room);
        // The last line's three buttons, each text in its own.
        const std::pair<int, const char*> pad_buttons[] = {
            {GamepadScreen::kDefaultRow, "DEFAULTS"}, {GamepadScreen::kGravisRow, "GRAVIS GAMEPAD"}, {GamepadScreen::kBackRow, "BACK"}};
        for (const auto& [row, label] : pad_buttons) {
            const GamepadScreen::Rect button = pad.row_rect(row);
            fits("controller button row", GamepadScreen::kFont, tr(label), button.x1 - button.x0 - 2 * 4);
        }
        for (const char* label : kPadButtonLabels) fits("controller button", GamepadScreen::kFont, tr(label), value_room);
        for (const char* label : {"NONE", "PRESS A KEY..."}) fits("controller value", GamepadScreen::kFont, tr(label), value_room);
        // The hints under the rows (font 7), inside the frames.
        for (const char* hint : {"PRESS A BUTTON OR PUSH A STICK   ESC: CANCEL", "CLICK: ASSIGN A BUTTON   DEL: CLEAR"})
            fits("controller hint", 7, tr(hint), 600 - 2 * 10);
        for (const char* hint : {"PRESS A KEY OR A MOUSE BUTTON   ESC: CANCEL", "CLICK: ASSIGN A KEY   DEL: CLEAR"})
            fits("keyboard hint", 7, tr(hint), 624 - 2 * 10);
        fits("keyboard title", kFont, tr("KEYBOARD AND MOUSE"), 600);

        // The online question and the seed window: lines in the window
        // (80..559, its frames 3 pixels in), names in their buttons.
        const UpdatesQuestion question(fonts);
        const int ask_room = 480 - 2 * 16;
        for (const char* line : {"ONLINE UPDATES", "CHECK ONLINE FOR NEW VERSIONS", "AND NEWS OF THE PORT?"})
            fits("question line", UpdatesQuestion::kFont, tr(line), ask_room);
        for (const char* line : {"CHOOSE YOUR GAME", "ORIGINAL: NO ENHANCEMENTS", "THEY CAN BE CHANGED IN OPTIONS"})
            fits("edition line", EditionQuestion::kFont, tr(line), ask_room);
        for (const char* label : {"ORIGINAL", "ENHANCED"})
            fits("edition button", EditionQuestion::kFont, tr(label), EditionQuestion::kButtonWidth - 2 * 8);
        const UpdatesQuestion::Rect yes = question.button(true);
        for (const char* label : {"YES", "NO"}) fits("question button", UpdatesQuestion::kFont, tr(label), yes.x1 - yes.x0 + 1 - 2 * 8);
        // The news window: its title, "no news", its "back" button (180 wide).
        for (const char* text : {"NEWS", "NO NEWS"}) fits("news", NewsScreen::kFont, tr(text), 460);
        fits("news back", NewsScreen::kFont, tr("BACK"), 180 - 2 * 8);
    }
    select_language("");
}

}  // namespace

// The MG-6 minigun (port addition, minigun.hpp) on No Regret's data: its
// shapes 0x7F1 and 0x7F2 drawn in, its record and its belts named, F10 gives
// it loaded and 20 belts in an ammunition slot (13..20), and the Silencer
// carries it in all sixteen directions.
void test_minigun(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.config().voxel_silencer = false;  // the sprites, whatever CRUSADER.CFG says
    CHECK(game.minigun_art().installed() && game.minigun_art().carry_ready());
    CHECK(std::string(dtable::weapon_name(minigun::kWeapon)) == "MG-6 MINIGUN");
    CHECK(dtable::ammo_shape(minigun::kWeapon) == minigun::kBelt && dtable::clip_size(minigun::kWeapon) == 200);
    game.new_game(0);
    game.update(kFrameUs);
    if (game.movie()) {
        game.key(0x01, false, true, 0, 0x1B);
        for (int i = 0; game.movie() && i < 200; ++i) game.update(kFrameUs);
        game.key(0x01, false, false, 0);
    }
    for (int i = 0; i < 60; ++i) game.update(kFrameUs);
    World& w = game.world();
    w.state.cheats.enabled = w.state.cheats.on = true;
    game.key(0x44, false, true, 0, 0);
    game.key(0x44, false, false, 0, 0);
    const ObjId gun = carried(w, minigun::kWeapon), belts = carried(w, minigun::kBelt);
    int belt_slot = 0;
    for (int s = 0; s < w.equip_slots(); ++s)
        if (belts && w.npc_equip(1, s) == belts) belt_slot = s;
    std::printf("minigun: F10 gives gun %u (%d rounds), belts %d in slot %d\n", gun, gun ? w.get(gun)->quality : -1,
                belts ? static_cast<int>(w.get(belts)->quality) : 0, belt_slot);
    CHECK(gun && w.get(gun)->quality == 200 && belts && w.get(belts)->quality == minigun::kMaxBelts);
    CHECK(belt_slot >= ammo_slots(w).first && belt_slot <= ammo_slots(w).last);
    for (int s = weapon_slots(w).first; s <= weapon_slots(w).last; ++s)
        if (gun && w.npc_equip(1, s) == gun) w.set_npc_word(1, npc::kWeapon, static_cast<std::uint16_t>(s));
    // In the combat stance, where the big guns show, once the opening has
    // brought him on screen (--png: minigun-04.png, minigun-13.png).
    for (int i = 0; i < 300; ++i) game.update(kFrameUs);
    for (const int dir : {4, 13}) {
        w.npc_record(1)[npc::kDirection] = static_cast<std::uint8_t>(dir);
        do_anim(game.kernel(), w, game.animations(), 1, 4, kDirCurrent);
        for (int i = 0; i < 30; ++i) game.update(kFrameUs);
        shot(game, dir == 4 ? "minigun-04.png" : "minigun-13.png");
    }
    int drawn = 0;
    for (int dir = 0; dir < 16; ++dir) {
        const MinigunArt::Carry c = game.minigun_art().carry_at(static_cast<float>(dir));
        const ShapeFrame* f = game.minigun_art().carry_frame(c.yaw);
        drawn += f && f->width > 0 && f->height > 0;
    }
    std::printf("minigun: carried in %d directions of 16\n", drawn);
    CHECK(drawn == 16);
}

// The RG-1 rail gun (port addition, railgun.hpp) on No Regret's data: shape
// 0x7F3 drawn in, its record named and without ammunition, F10 gives it, and
// held two seconds its beam turns a guard in its line to dust (0x59C).
void test_railgun(const std::filesystem::path& data) {
    Game game(data, saves_dir());
    game.config().voxel_silencer = false;
    CHECK(game.railgun_art().installed());
    CHECK(std::string(dtable::weapon_name(railgun::kWeapon)) == "RG-1 RAIL GUN");
    CHECK(dtable::ammo_shape(railgun::kWeapon) == 0);
    game.new_game(0);
    for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
    for (int i = 0; i < 60; ++i) game.update(kFrameUs);
    World& w = game.world();
    w.state.cheats.enabled = w.state.cheats.on = true;
    game.key(0x44, false, true, 0, 0);
    game.key(0x44, false, false, 0, 0);
    const ObjId gun = carried(w, railgun::kWeapon);
    CHECK(gun != 0);
    for (int s = weapon_slots(w).first; s <= weapon_slots(w).last; ++s)
        if (gun && w.npc_equip(1, s) == gun) w.set_npc_word(1, npc::kWeapon, static_cast<std::uint16_t>(s));
    CHECK(gun && w.active_weapon(1) == gun);
    for (int i = 0; i < 300; ++i) game.update(kFrameUs);
    w.npc_record(1)[npc::kDirection] = 4;
    do_anim(game.kernel(), w, game.animations(), 1, 4, kDirCurrent);
    for (int i = 0; i < 30; ++i) game.update(kFrameUs);
    w.set_npc_word(1, npc::kEnergy, 2000);
    // One guard in front of him, the others out of the way.
    ObjId guard = 0;
    const Item* player = w.get(1);
    for (ObjId id = 2; id < 0x100; ++id) {
        const Item* it = w.get(id);
        if (!it || w.is_dead(id)) continue;
        if (!guard && !it->off_map && w.npc_hp(id) != 0 && takes_full_bullet_damage(w, it->shape) &&
            game.animations().action(it->shape, 0x12)) {
            guard = id;
            w.move_item(id, player->x + kDirectionDx[4] * 96, player->y + kDirectionDy[4] * 96, player->z);
        } else {
            w.move_item(id, it->x, it->y, 0xFE);
        }
    }
    CHECK(guard != 0);
    Surface8 screen(640, 480);
    int fired_at = -1, spent = 0;
    bool dust = false;
    game.key(0x39, false, true, 0, ' ');
    for (int i = 0; i < 200; ++i) {
        const int energy = w.npc_mana(1);
        game.update(kFrameUs);
        game.render(screen);  // the gun's tip
        const RailCharger* charger = railgun_charger(game.kernel(), w);
        if (fired_at < 0 && charger && charger->shots() > 0) fired_at = i, spent = energy - w.npc_mana(1);
        if (const Item* it = w.get(guard); it && it->shape == 0x59C) dust = true;
        if (i == 100) shot_shown(game, "railgun-charge.png");
        if (fired_at >= 0 && i == fired_at + 4) shot_shown(game, "railgun-beam.png");
        if (fired_at >= 0 && i == fired_at + 20) shot_shown(game, "railgun-helix.png");
    }
    game.key(0x39, false, false, 0, 0);
    std::printf("railgun: F10 gives gun %u, fired at frame %d for %d of energy, guard %s\n", gun, fired_at, spent,
                dust ? "turned to dust" : "still whole");
    CHECK(fired_at >= railgun::kChargeTicks - 2 && fired_at <= railgun::kChargeTicks + 40);
    CHECK(dust && (w.is_dead(guard) || !w.get(guard)));
    // A shot takes 500; the shield may take a guard's hit in the same frame.
    CHECK(spent >= 500 && spent <= 800);
}

// Port addition, the advanced AI (hunt.hpp) on No Regret's data: two armed
// humans of the first map, set side by side out of the player's sight, hunt
// him for 40 s. They see him, hide between their bursts, and one goes round
// him; they step aside or kneel (enemy_moves.hpp); the original's do none of
// it. Then one that cannot see him turns to a
// decoy (a spider bomb, 0x584) it can shoot at, as the original's does.
void test_advanced_ai(const std::filesystem::path& data) {
    for (const bool advanced : {false, true}) {
        Game game(data, saves_dir());
        game.config().advanced_ai = advanced;
        // The six armed humans of the data have the moves; its robots do not.
        for (const int shape : {0x4D1, 0x371, 0x1B4, 0x2DF, 0x308, 0x57A}) {
            const auto s = static_cast<std::uint16_t>(shape);
            CHECK(can_side_step(game.animations(), s) && can_kneel(game.animations(), s));
            const AnimAction* kneel = game.animations().action(s, EnemyMoves::kKneel);
            const AnimAction* stand = game.animations().action(s, 4);
            if (!kneel || !stand) continue;
            const auto& frames = game.shapes().get(s)->frames();
            for (int d = 0; d < 16; ++d) CHECK(frames[kneel->frame(d, 0)->frame].yoff + 2 <= frames[stand->frame(d, 0)->frame].yoff);
        }
        for (const int shape : {0x319, 0x30C, 0x5E2, 0x338, 0x383, 0x385, 0x4E6, 0x5B1})
            CHECK(!can_kneel(game.animations(), static_cast<std::uint16_t>(shape)));
        game.new_game(0);
        for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
        for (int i = 0; i < 360; ++i) game.update(kFrameUs);
        World& w = game.world();
        const AnimDat& anims = game.animations();
        std::vector<ObjId> pack;
        for (ObjId id = 2; id < 0x100; ++id) {
            const Item* i = w.get(id);
            if (!i || w.is_dead(id)) continue;
            if (pack.size() < 2 && w.active_weapon(id) != 0 && takes_full_bullet_damage(w, i->shape) &&
                anims.action(i->shape, 0x24) && anims.action(i->shape, 0x24)->looping())
                pack.push_back(id);
            w.move_item(id, i->x, i->y, 0xFE);
        }
        CHECK(pack.size() == 2);
        if (pack.size() < 2) return;
        RouteSearch flood(w, anims, 1, 1, {}, -1, 700);
        flood.advance(700);
        const World::Point player = w.location(*w.get(1));
        std::vector<World::Point> starts;
        for (const auto& place : flood.places()) {
            if (place.cost < 400 || starts.size() == 2) continue;
            const ObjId id = pack[starts.size()];
            if (!starts.empty()) {
                const int away = std::max(std::abs(starts[0].x - place.at.x), std::abs(starts[0].y - place.at.y));
                if (away < 72 || away > 200) continue;
            }
            w.move_item(id, place.at.x, place.at.y, place.at.z);
            if (!sees_target(w, anims, id, 1)) starts.push_back(place.at);
        }
        CHECK(starts.size() == 2);
        if (starts.size() < 2) return;
        for (const ObjId id : pack) {
            clear_in_combat(game.kernel(), w, anims, id);
            set_activity(game.kernel(), w, anims, id, 1);
            set_activity(game.kernel(), w, anims, id, 5);
        }
        const auto attack_of = [&](ObjId id) {
            return dynamic_cast<AttackProcess*>(game.kernel().find_process(id, AttackProcess::kType));
        };
        const std::size_t faults = game.machine().faults().size();
        const int shots = game.shots_fired();
        int seen = 0, covers = 0, flanks = 0, dodges = 0, moves = 0;
        for (int f = 0; f < 40 * 60; ++f) {
            if (auto r = w.npc_record(1); !r.empty()) r[0] = 0xFF, r[1] = 0;
            for (const ObjId id : pack)
                if (auto r = w.npc_record(id); w.get(id) && !w.is_dead(id)) r[0] = 120, r[1] = 0;
            game.update(kFrameUs);
            int c = 0, n = 0, m = 0;
            bool sees = false;
            for (const ObjId id : pack) {
                if (!w.get(id) || w.is_dead(id)) continue;
                sees = sees || sees_target(w, anims, id, 1);
                moves += is_enemy_move(w.npc_word(id, npc::kLastAnim));
                if (const AttackProcess* a = attack_of(id)) {
                    c += a->hunting().covers, n += a->hunting().flanks;
                    m += a->hunting().kneels + a->hunting().side_steps;
                }
            }
            seen += sees;
            covers = std::max(covers, c);
            flanks = std::max(flanks, n);
            dodges = std::max(dodges, m);
        }
        std::printf("advanced AI %d: seen %d ticks of 2400, %d shots, %d covers, %d times round, %d dodges (%d ticks)\n", advanced, seen,
                    game.shots_fired() - shots, covers, flanks, dodges, moves);
        CHECK(seen > 600 && game.shots_fired() > shots);
        CHECK(advanced ? covers + flanks > 0 : covers + flanks == 0);
        CHECK(advanced ? dodges > 0 && moves > 0 : dodges == 0 && moves == 0);
        CHECK(game.machine().faults().size() == faults);

        // The decoy: the player gone, high above the level, a spider bomb beside the hunter.
        const ObjId hunter = w.get(pack[0]) && !w.is_dead(pack[0]) ? pack[0] : pack[1];
        for (const ObjId id : pack)
            if (id != hunter && w.get(id)) w.move_item(id, w.get(id)->x, w.get(id)->y, 0xFE);
        w.move_item(1, player.x, player.y, 252);
        ObjId bomb = 0;
        bool placed = false, hidden = true, drawn = false;
        for (int f = 0; f < 15 * 60 && !drawn; ++f) {
            // Where it can shoot at it, whichever way it went meanwhile.
            if (f % 60 == 0) {
                const Item* h = w.get(hunter);
                if (!h || w.is_dead(hunter)) break;
                placed = false;
                if (const Item* b = w.get(bomb); !b || b->shape != 0x584) bomb = w.create(0x584, 0);  // it was shot
                if (!w.get(bomb)) break;
                h = w.get(hunter);
                for (int dir = 0; dir < 16 && !placed; dir += 2) {
                    w.move_item(bomb, h->x + kDirectionDx[dir] * 128, h->y + kDirectionDy[dir] * 128, h->z & 0xFF);
                    const Item* b = w.get(bomb);
                    const int d = closest_direction_in_range(h->x, h->y, b->x, b->y, 16, 0, 15);
                    placed = fire_distance(w, anims, hunter, bomb, d) != 0;
                }
            }
            game.update(kFrameUs);
            hidden = hidden && !sees_target(w, anims, hunter, 1);
            drawn = bomb != 0 && w.npc_word(hunter, npc::kTarget) == bomb;
        }
        std::printf("advanced AI %d: decoy placed %d, the player hidden %d, drawn to it %d\n", advanced, placed, hidden,
                    drawn);
        if (advanced) CHECK(drawn);
    }
}

// Port addition, the advanced AI (activity.hpp): an idle guard of the first map,
// the only NPC around. In sight of the player it fights at once when it faces
// him; out of his sight it hears him fire, and only knows where he fired from,
// also when it paces first (activity 12 is No Regret's own there).
void test_advanced_ai_alert(const std::filesystem::path& data) {
    struct Case { bool in_sight, facing, shoot; std::uint8_t alarmed; };
    for (const Case c : {Case{true, true, false, 5}, Case{true, false, false, 5}, Case{false, false, false, 5},
                         Case{false, false, true, 5}, Case{false, false, true, 12}}) {
        Game game(data, saves_dir());
        game.config().advanced_ai = true;
        game.new_game(0);
        for (int i = 0; i < 300 && game.in_movie(); ++i) game.update(kFrameUs);
        for (int i = 0; i < 360; ++i) game.update(kFrameUs);
        World& w = game.world();
        const AnimDat& anims = game.animations();
        ObjId guard = 0;
        for (ObjId id = 2; id < 0x100; ++id) {
            const Item* i = w.get(id);
            if (!i || w.is_dead(id)) continue;
            if (guard == 0 && w.active_weapon(id) != 0 && takes_full_bullet_damage(w, i->shape) &&
                anims.action(i->shape, 0x24) && anims.action(i->shape, 0x24)->looping())
                guard = id;
            w.move_item(id, i->x, i->y, 0xFE);
        }
        CHECK(guard != 0);
        if (guard == 0) return;
        const World::Point player = w.location(*w.get(1));
        w.set_view_size(1200, 720);
        w.set_camera(player.x, player.y, player.z & 0xFF);
        game.update(kFrameUs);
        RouteSearch flood(w, anims, 1, 1, {}, -1, 2500);
        flood.advance(2500);
        bool placed = false;
        World::Point at{};
        for (const auto& place : flood.places()) {
            if (place.cost < (c.in_sight ? 200 : 450)) continue;
            at = place.at;
            w.move_item(guard, at.x, at.y, at.z);
            if (!w.is_mostly_in_combat_zone(*w.get(guard))) continue;
            const bool sees = sees_target(w, anims, guard, 1) &&
                              fire_distance(w, anims, guard, 1, direction_8(at.x, at.y, player.x, player.y)) != 0;
            placed = c.in_sight ? sees : !sees_target(w, anims, guard, 1) && range_if_visible(w, guard, 1) == 0;
            if (placed) break;
        }
        CHECK(placed);
        if (!placed) return;
        clear_in_combat(game.kernel(), w, anims, guard);
        auto r = w.npc_record(guard);
        r[npc::kStance] &= static_cast<std::uint8_t>(~0x01);
        r[npc::kDefaultActivity + 2] = 1, r[npc::kDefaultActivity + 3] = 0;
        r[npc::kDefaultActivity + 4] = c.alarmed, r[npc::kDefaultActivity + 5] = 0;
        r[npc::kActivity] = r[npc::kActivity + 1] = 0;
        set_activity(game.kernel(), w, anims, guard, 1);
        const int towards = direction_8(at.x, at.y, player.x, player.y);
        do_anim(game.kernel(), w, anims, guard, 0, c.facing ? towards : (towards + 8) & 0xF, 10000, false);
        for (int f = 0; f < 3; ++f) game.kernel().run_slice();
        CHECK(!in_combat(w, guard));
        if (c.shoot) fire_weapon(game.kernel(), w, anims, 1, 0, 0, 32, 0, 1, false);
        // Then he is gone: always somewhere of the view it does not see.
        const auto vanish = [&] {
            const auto hidden = [&] {
                return w.is_partly_in_combat_zone(*w.get(1)) && !sees_target(w, anims, guard, 1);
            };
            const Item& p = *w.get(1);
            if ((p.x != player.x || p.y != player.y) && hidden()) return;
            for (const auto& place : flood.places()) {
                if (std::max(std::abs(place.at.x - player.x), std::abs(place.at.y - player.y)) < 0x60) continue;
                w.move_item(1, place.at.x, place.at.y, place.at.z);
                if (hidden()) return;
            }
        };
        // What it knows until it sees him.
        const auto from_noise = [&](const World::Point& p) {
            return std::max(std::abs(p.x - player.x), std::abs(p.y - player.y));
        };
        int fights = -1, nearest = from_noise(at), knew = 0;
        const int first = nearest;
        bool guessed = false, paced = false;
        for (int f = 0; f < (c.shoot ? 12 * 60 : 3 * 60); ++f) {
            if (auto p = w.npc_record(1); !p.empty()) p[0] = 0xFF, p[1] = 0;
            if (c.shoot) vanish();
            game.update(kFrameUs);
            if (!w.get(guard) || w.is_dead(guard)) break;
            if (fights < 0 && in_combat(w, guard)) fights = f;
            if (!c.shoot) continue;
            if (sees_target(w, anims, guard, 1)) break;
            const auto* a = dynamic_cast<AttackProcess*>(game.kernel().find_process(guard, AttackProcess::kType));
            if (!a || !a->hunting().started) continue;
            ++knew;
            guessed = guessed || a->hunting().seen_at != 0 || from_noise(a->hunting().known) != 0;
            paced = paced || w.npc_word(guard, npc::kActivity) == 10;
            nearest = std::min(nearest, from_noise(w.location(*w.get(guard))));
        }
        std::printf("advanced AI: guard in sight %d, facing %d, shot %d, alarmed %d: fights after %d; knew of the noise "
                    "%d ticks, guessed %d, paced %d, from %d to %d of it\n", c.in_sight, c.facing, c.shoot, c.alarmed,
                    fights, knew, guessed, paced, first, nearest);
        CHECK((fights >= 0 && fights <= 12) == ((c.in_sight && c.facing) || c.shoot));
        if (c.shoot) CHECK(knew > 0 && !guessed && nearest < first);
        if (c.alarmed == 12) CHECK(paced);
    }
}

int main(int argc, char** argv) {
    set_languages_dir(CRUSADER_LANGUAGES_DIR);  // the French texts (languages/fr/port.txt)
    if (argc < 2 || !std::filesystem::exists(std::filesystem::path(argv[1]) / "STATIC")) {
        std::printf("regret_data_tests: no game data, skipped\n");
        return 0;
    }
    const std::filesystem::path data = argv[1];
    for (int i = 2; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--png") g_png_dir = argv[++i];
    }
    if (argc > 2 && std::string(argv[2]) == "--spider-mine") {
        test_spider_mine(data);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && std::string(argv[2]) == "--keycard-display") {
        test_keycard_display(data);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && std::string(argv[2]) == "--christmas-trees") {
        test_christmas_trees(data);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && std::string(argv[2]) == "--advanced-ai") {
        test_advanced_ai(data);
        test_advanced_ai_alert(data);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && std::string(argv[2]) == "--autosave-question") {
        test_autosave_question(data);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && std::string(argv[2]) == "--railgun") {
        test_railgun(data);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && std::string(argv[2]) == "--wall-guns") {
        test_wall_guns_after_load(data);
        return failures == 0 ? 0 : 1;
    }
    try {
        test_detection(data);
        test_online_texts_fit(data);
        test_menu_texts_fit(data);
        test_autosave_question(data);
        test_shapes(data);
        test_tables(data);
        test_new_game(data);
        test_saved_busy_items(data);
        test_switched_off_monitor(data);
        test_wall_guns_after_load(data);
        test_spider_mine(data);
        test_keypad_autosave(data);
        test_movie_shows_status_bar(data);
        test_shot_floor_mine(data);
        test_shot_frames_past_255(data);
        test_barrel_leaks(data);
        test_fixture_lights(data);
        test_ceiling_lights_in_game(data);
        test_wall_lamps_and_alarms(data);
        test_regret_lamps(data);
        test_debris_lies_flat(data);
        test_arcs_and_fires(data);
        test_transformers_broken_together(data);
        test_scenery_debris(data);
        test_editor_level_shows(data);
        test_editor_switch_wall(data);
        test_christmas_trees(data);
        test_keycard_display(data);
        test_regret_machines_smoulder(data);
        test_pierced_pipes_leak(data);
        test_valve_steam_not_doubled(data);
        test_aim_behind_while_running(data);
        test_remains_loot(data);
        test_hack_mover(data);
        test_start_up(data);
        test_load_screen(data);
        test_help_screen(data);
        test_menu_voices(data);
        test_no_enhancements_voice_in_german(data);
        test_minigun(data);
        test_railgun(data);
        test_advanced_ai(data);
        test_advanced_ai_alert(data);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: exception: %s\n", e.what());
        ++failures;
    }
    if (failures != 0) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("regret_data_tests: ok\n");
    return failures == 0 ? 0 : 1;
}
