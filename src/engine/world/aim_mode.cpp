#include "engine/world/aim_mode.hpp"

#include "engine/world/actor_anim.hpp"
#include "engine/world/attack.hpp"
#include "engine/world/moving_fire.hpp"
#include "engine/world/projectile.hpp"
#include "engine/world/sprite_process.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace crusader {

namespace {

constexpr int kCrosshairDistance = 200;
constexpr std::uint32_t kRecheckTicks = 60;
constexpr std::uint16_t kNoAimShape = 0x576;
constexpr std::uint16_t kAlsoAimShape = 0x580;
constexpr std::uint16_t kActionRaise = 7;
constexpr std::uint8_t kKeyLeft = 0x4B;
constexpr std::uint8_t kKeyRight = 0x4D;

bool in(std::uint16_t v, std::initializer_list<std::uint16_t> set) {
    return std::find(set.begin(), set.end(), v) != set.end();
}

bool kneeling(const World& world, ObjId id) {  // Actor::I_isKneeling
    const auto r = world.npc_record(id);
    return !r.empty() && (r[npc::kFlags13] & 0x04);
}

// ITEM_10a8_30a8: TYPEFLAG byte 0 bit 4.
bool markable(const World& world, ObjId id) {
    const Item* item = world.get(id);
    const ShapeInfo* info = item ? world.shape_info(item->shape) : nullptr;
    return info && info->is(ShapeInfo::kOccludes);
}

int npc_dir(const World& world, ObjId id) { return world.npc_direction(id) & 0xF; }

// TRACKER_1128_0158 for the controlled NPC, in 16 directions (with precise
// aim, only a target it can reach).
ObjId target_in(const World& world, const AnimDat& anims, int dir) {
    return find_target(world, world.state.controlled_npc, dir, true, &anims);
}

// 1138:0459 / Item_I_move: where the marker of `target` goes when the target
// is at (x, y, z).
// @orig 1148:04A5
// No Regret (1148:04A5): the same, but for the marker frames (designate).
World::Point marker_place(const World& world, ObjId target, std::int32_t x, std::int32_t y, std::int32_t z) {
    const Item* item = world.get(target);
    const ShapeInfo* info = item ? world.shape_info(item->shape) : nullptr;
    const int fx = info ? info->footpad_x : 0, fy = info ? info->footpad_y : 0;
    int h = info ? info->footpad_z : 0;
    if (h >= 4) h = (h >> 1) + 1;
    else if (h >= 2) h >>= 1;
    if (!is_npc_id(target)) {
        if (h >= 2) h -= 2;
        else if (h == 1) h = 0;
    }
    World::Point p{static_cast<std::uint16_t>(x), static_cast<std::uint16_t>(y), (h * 8 + z) & 0xFF};
    if (fx > fy) p.x = static_cast<std::uint16_t>(p.x - (fx >> 1) * 16);
    else if (fy > fx) p.y = static_cast<std::uint16_t>(p.y - (fy >> 1) * 16);
    return p;
}

// SPRITE_1150_065D: height of the muzzle in the first firing frame of the
// NPC's shot facing `dir` (0 when there is none; the original then adds an
// unset value).
// @orig 1160:087B
int muzzle_height(const World& world, const AnimDat& anims, ObjId id, int dir) {
    const Item* item = world.get(id);
    if (!item) return 0;
    const std::uint16_t action = remap_action(world, id, kneeling(world, id) ? 0x2A : 8);
    const AnimAction* a = anims.action(item->shape, action);
    for (std::size_t i = 0; a && i < a->frame_count(); ++i) {
        const AnimFrame* f = a->frame(dir, i);
        if (f && f->fires_weapon()) return f->muzzle_z * 8;
    }
    return 0;
}

// The centre of the controlled NPC (getCX, getCY), where the crosshair turns.
World::Point npc_centre(const World& world, const Item& npc) {
    const ShapeInfo* info = world.shape_info(npc.shape);
    return {static_cast<std::uint16_t>(npc.x - (info ? info->footpad_x : 0) * 8),
            static_cast<std::uint16_t>(npc.y - (info ? info->footpad_y : 0) * 8), npc.z & 0xFF};
}

double wrap_degrees(double deg) {
    deg = std::fmod(deg, 360.0);
    return deg < 0 ? deg + 360.0 : deg;
}

// Port addition, precise aim with the right stick: the target the stick points
// at on screen. The candidates are those find_target could take (tracked, in
// the combat zone, within 0x400) that the NPC has a line of fire to in their
// own direction. Each is seen from the crosshair's centre (the NPC's centre at
// the muzzle's height) to its aim point, projected as the screen shows it,
// height included: a target on the floor below shows lower than its place on
// the ground. The nearest in angle to the stick within kStickCone wins; the
// current one is kept unless another is clearly nearer.
constexpr double kStickCone = 20.0;
constexpr double kStickKeep = 5.0;

// @orig none: port-only directional aiming
ObjId stick_pick(const World& world, const AnimDat& anims, double screen_deg) {
    const ObjId id = world.state.controlled_npc;
    const Item* npc = world.get(id);
    if (!npc) return 0;
    const World::Point centre = npc_centre(world, *npc);
    const int eye = (npc->z & 0xFF) + muzzle_height(world, anims, id, npc_dir(world, id));
    ObjId best = 0;
    double best_off = kStickCone;
    for (const ObjId t : world.tracked()) {
        const Item* item = t != 0 && t != id ? world.get(t) : nullptr;
        if (!item || (is_npc_id(t) && world.is_dead(t)) || !world.is_partly_in_combat_zone(*item)) continue;
        const int reach =
            std::max({std::abs(static_cast<std::int16_t>(npc->x - item->x)), std::abs(static_cast<std::int16_t>(npc->y - item->y)),
                      std::abs((npc->z & 0xFF) - (item->z & 0xFF))});
        if (reach > 0x400) continue;
        const World::Point a = aim_point(world, id, t);
        // render.hpp: sx = x/4 - y/4, sy = x/8 + y/8 - z, with x and y doubled
        // from the items' units.
        const double dx = static_cast<std::int16_t>(a.x - centre.x), dy = static_cast<std::int16_t>(a.y - centre.y);
        const double sx = (dx - dy) / 2, sy = (dx + dy) / 4 - (a.z - eye);
        if (std::abs(sx) + std::abs(sy) < 8) continue;
        double off = std::abs(wrap_degrees(std::atan2(-sy, sx) * 180.0 / 3.14159265358979 - screen_deg));
        off = std::min(off, 360.0 - off);
        if (t == world.state.aim.stick_target) off -= kStickKeep;
        if (off >= best_off) continue;
        const int dir = closest_direction_in_range(npc->x, npc->y, item->x, item->y, 16, 0, 15);
        bool muzzle = false;
        if (fire_distance(world, anims, id, t, dir, 0, 0, 0, &muzzle) == 0 && muzzle) continue;
        best = t;
        best_off = off;
    }
    return best;
}

void search_after_turn(Kernel& kernel, World& world, const AnimDat& anims, int dir) {
    const ObjId found = target_in(world, anims, dir);
    if (found == 0) designate(kernel, world, anims, 0);
    else if (found != world.state.aim.target) designate(kernel, world, anims, markable(world, found) ? found : 0);
}

// A shape without action 1 (the turret of the surveillance monitors) never
// aims (DS:2864): out of the mode, the arrows turn it by one of its 16
// directions (turn_crosshair). The stick turns it at once to the direction
// nearest the one it points at on screen, or with precise aim to the one of
// the target it picks there (its shots then take that target first,
// find_target), with the same combat stance.
// @orig none: port-only directional aiming
void stick_turn_no_stand(Kernel& kernel, World& world, const AnimDat& anims, double screen_deg) {
    GameState::Aim& aim = world.state.aim;
    const ObjId id = world.state.controlled_npc;
    const Item* npc = world.get(id);
    if (!npc) return;
    aim.stick_target = world.precise_aim() ? stick_pick(world, anims, screen_deg) : 0;
    const Item* target = aim.stick_target ? world.get(aim.stick_target) : nullptr;
    int wanted;
    if (target) {
        wanted = closest_direction_in_range(npc->x, npc->y, target->x, target->y, 16, 0, 15);
    } else {
        const World::Point centre = npc_centre(world, *npc);
        const double r = world_angle_of_screen(screen_deg) * 3.14159265358979 / 180.0;
        wanted = direction_16(centre.x, centre.y, centre.x + std::lround(200 * std::cos(r)),
                              centre.y + std::lround(200 * std::sin(r)));
    }
    if (wanted == npc_dir(world, id) || actor_busy(kernel, id)) return;
    do_anim(kernel, world, anims, id, kneeling(world, id) ? 0x2E : 4, wanted);
}

}  // namespace

// The actions that keep the aiming mode, and those counted as turns. In No
// Regret action 5 is a turn instead of an aiming action, and the rolls
// (0x1B, 0x33, 0x34, 0x35) are turns too.
bool aim_action(const World& world, std::uint16_t a) {
    if (a == 5) return world.remorse();
    return in(a, {2, 4, 6, 7, 8, 0xC, 0xD, 0xF, 0x24, 0x25, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F, 0x32, 0x36});
}

bool turn_action(const World& world, std::uint16_t a) {
    if (!world.remorse() && in(a, {5, 0x1B, 0x33, 0x34, 0x35})) return true;
    return in(a, {0x17, 0x18, 0x19, 0x1C, 0x1D, 0x27, 0x3D, 0x3E});
}

// For the controlled NPC; in No Remorse also for shape 0x580.
// @orig 10F8:039A
void aim_after_do_anim(Kernel& kernel, World& world, const AnimDat& anims, ObjId actor, std::uint16_t action,
                       Pid pid) {
    const Item* item = world.get(actor);
    if (actor != world.state.controlled_npc && !(world.remorse() && item && item->shape == kAlsoAimShape)) return;
    if (aim_action(world, action)) {
        enter_aim_mode(kernel, world, anims);
    } else {
        leave_aim_mode(kernel, world);
        // Port addition (moving_fire.hpp): the moves he fires during go on firing.
        if (world.hooks().reset_fire && !moving_fire_action(world, actor, action)) world.hooks().reset_fire();
    }
    if (turn_action(world, action)) {
        if (auto* anim = dynamic_cast<ActorAnimProcess*>(kernel.get(pid))) anim->mark_turning();
    }
}

// In No Regret, not while the player is in stasis and controlled.
// @orig 1148:02D7
void enter_aim_mode(Kernel& kernel, World& world, const AnimDat& anims) {
    GameState::Aim& aim = world.state.aim;
    if (!world.remorse() && world.state.avatar_in_stasis && world.state.controlled_npc == 1) return;
    const Item* npc = world.get(world.state.controlled_npc);
    if (aim.turns != 0 || !npc || npc->shape == kNoAimShape) return;
    aim.crosshair_dirty = true;
    if (aim.active || aim.no_stand) return;
    aim.marked_dir = 0x10;
    place_crosshair(world, anims);
    aim.active = true;
    redesignate(kernel, world, anims);
}

// @orig 1148:06EC
void leave_aim_mode(Kernel& kernel, World& world) {
    GameState::Aim& aim = world.state.aim;
    if (!aim.active) return;
    world.state.screen_sprites.remove(aim.crosshair);
    aim.crosshair = -1;
    aim.angle = 1000;
    aim.active = false;
    if (aim.marker_pid != 0) {
        if (Process* marker = kernel.get(aim.marker_pid)) marker->terminate();
    }
    if (aim.marker != -1) {
        world.state.screen_sprites.remove(aim.marker);
        aim.marker = -1;
    }
    aim.target = 0;
    aim.stick_target = 0;
    aim.stick_turn_pending = false;
}

// @orig 1148:0762
void place_crosshair(World& world, const AnimDat& anims) {
    GameState::Aim& aim = world.state.aim;
    const ObjId id = world.state.controlled_npc;
    const Item* npc = world.get(id);
    if (!npc) return;
    const ShapeInfo* info = world.shape_info(npc->shape);
    std::int16_t x = static_cast<std::int16_t>(npc->x - (info ? info->footpad_x : 0) * 8);  // getCX
    std::int16_t y = static_cast<std::int16_t>(npc->y - (info ? info->footpad_y : 0) * 8);  // getCY
    const int dir = npc_dir(world, id);
    const auto z = static_cast<std::uint8_t>(world.location(*npc).z + muzzle_height(world, anims, id, dir));
    if (aim.angle > 360) {
        aim.angle = (22 * dir + 5 + 270) % 360;
        if (const auto heading = world.player_action_heading(); id == 1 && world.free_player_movement() && heading)
            aim.angle = static_cast<int>(std::lround(wrap_degrees(*heading * 22.5 - 90.0))) % 360;
    }
    const TrigTables& trig = world.trig();
    // PFLOAT_12d0_02a7: 16.16 times 200, whole part.
    x = static_cast<std::int16_t>(x + ((static_cast<std::int64_t>(trig.cos_deg(aim.angle)) * kCrosshairDistance) >> 16));
    y = static_cast<std::int16_t>(y + ((static_cast<std::int64_t>(trig.sin_deg(aim.angle)) * kCrosshairDistance) >> 16));
    if (aim.crosshair == -1) aim.crosshair = world.state.screen_sprites.add(kCrosshairShape, 0, x, y, z);
    else world.state.screen_sprites.move(aim.crosshair, x, y, z);
    aim.crosshair_dirty = false;
}

void refresh_crosshair(World& world, const AnimDat& anims) {
    if (world.state.aim.active && world.state.aim.crosshair_dirty) place_crosshair(world, anims);
}

// No Regret (1148:1768): outside the aiming mode, a busy controlled NPC
// without action 1 has its running animation turned one step by the arrows,
// at most every 12 ticks (the original turns it to an unset direction on
// another key; the port leaves it).
// @orig 1148:1768
void turn_crosshair(Kernel& kernel, World& world, const AnimDat& anims, std::uint8_t scancode, bool walk_only,
                    int& dir, int& action) {
    GameState::Aim& aim = world.state.aim;
    const ObjId id = world.state.controlled_npc;
    const int current = npc_dir(world, id);
    int wanted = current;
    bool turned = false;
    if (!aim.active) {
        if (!aim.no_stand) return;
        if (actor_busy(kernel, id)) {
            if (world.remorse()) return;
            const std::uint32_t now = kernel.ticks();
            if (now < aim.busy_turn_time + 12) return;
            auto* anim = dynamic_cast<ActorAnimProcess*>(kernel.find_process(id, ActorAnimProcess::kType));
            if (anim && (scancode == kKeyLeft || scancode == kKeyRight))
                anim->set_direction((current + (scancode == kKeyLeft ? -1 : 1)) & 0xF);
            aim.busy_turn_time = now;
            return;
        }
        if (scancode == kKeyLeft) wanted = (current - 1) & 0xF;
        else if (scancode == kKeyRight) wanted = (current + 1) & 0xF;
        else return;
    }
    if (aim.no_stand) {
        // `dir` stays the mover's (a turn code for the arrows).
        action = kneeling(world, id) ? 0x2E : 4;
    } else {
        // 5 degrees (2 walking only), or half the mouse rate, at most 20.
        const GameState::MouseTurn& mouse = world.state.mouse_turn;
        const int step = mouse.active ? std::min(mouse.rate >> 1, 20) : walk_only ? 2 : 5;
        const bool analogue = id == 1 && world.free_player_movement();
        if (analogue && (scancode == kKeyLeft || scancode == kKeyRight) && aim.angle > 360)
            place_crosshair(world, anims);
        if (scancode == kKeyLeft) {
            turned = true;
            aim.angle -= step;
        } else if (scancode == kKeyRight) {
            turned = true;
            aim.angle += step;
        }
        if (turned) {
            if (analogue) aim.angle = (aim.angle % 360 + 360) % 360;
            place_crosshair(world, anims);
            const Item* npc = world.get(id);
            const ScreenSprite* cross = world.state.screen_sprites.get(aim.crosshair);
            if (npc && cross) {
                const ShapeInfo* info = world.shape_info(npc->shape);
                const std::int32_t cx = static_cast<std::uint16_t>(npc->x - (info ? info->footpad_x : 0) * 8);
                const std::int32_t cy = static_cast<std::uint16_t>(npc->y - (info ? info->footpad_y : 0) * 8);
                wanted = direction_16(cx, cy, cross->x, cross->y);
            }
            dir = wanted;
        }
        if (!turned || wanted != current) action = kneeling(world, id) ? 0x2E : 4;
    }
    if (world.state.target_designation && turned && wanted != current) search_after_turn(kernel, world, anims, wanted);
}

// @orig none: port-only directional aiming
int world_angle_of_screen(double screen_deg) {
    // render.hpp: a step (x, y) on the ground shows as (x - y, (x + y) / 2)
    // on screen (y down). Inverted: the screen direction (c, -s) comes from
    // the ground direction (c - 2 s, -c - 2 s).
    const double r = screen_deg * 3.14159265358979 / 180.0;
    const double c = std::cos(r), s = std::sin(r);
    const double deg = std::atan2(-c - 2 * s, c - 2 * s) * 180.0 / 3.14159265358979;
    return static_cast<int>(std::lround(wrap_degrees(deg))) % 360;
}

// @orig none: port-only directional aiming
void aim_at_angle(Kernel& kernel, World& world, const AnimDat& anims, double screen_deg, bool draw_when_holstered) {
    GameState::Aim& aim = world.state.aim;
    const ObjId id = world.state.controlled_npc;
    if (id == 0) return;
    if (aim.no_stand) {
        stick_turn_no_stand(kernel, world, anims, screen_deg);
        return;
    }
    if (!aim.active) {
        // A side step (0x1C, 0x1D: the strafe of the left stick sideways) is
        // a turning animation, which leaves the aiming mode until it ends
        // (aim_after_do_anim): the crosshair would vanish for the whole
        // strafe. While the stick aims, it stays shown at the stick's angle,
        // in the mode's own slot, which entering the mode again then moves.
        // Its process, from do_anim on (the last action is noted only once it
        // starts).
        ActorAnimProcess* side_step = nullptr;
        kernel.for_each_process([&](Process& p) {
            auto* anim = dynamic_cast<ActorAnimProcess*>(&p);
            if (anim && anim->owner() == id && (anim->action() == 0x1C || anim->action() == 0x1D)) side_step = anim;
        });
        if (aim.turns != 0 && side_step) {
            aim.angle = world_angle_of_screen(screen_deg);
            place_crosshair(world, anims);
            // Each side step goes by his own direction: one started facing
            // elsewhere (a run, the aim swung) is turned to face the aim, or
            // he would step across the way the stick asks.
            const Item* npc = world.get(id);
            const ScreenSprite* cross = world.state.screen_sprites.get(aim.crosshair);
            if (npc && cross) {
                const World::Point centre = npc_centre(world, *npc);
                const int wanted = direction_16(centre.x, centre.y, cross->x, cross->y);
                if (wanted != npc_dir(world, id)) side_step->set_direction(wanted);
            }
            return;
        }
        drop_stick_crosshair(world);
        if (aim.turns != 0) return;
        // With the weapon already out (a loaded game), the stick only has to
        // enter the aim mode. Otherwise it draws the weapon, as the fire key
        // does (7, remapped by the weapon; an aiming action, so the aim mode
        // follows), when the option allows it. The stick would otherwise do
        // nothing until the trigger was pressed first.
        if (actor_busy(kernel, id)) return;
        if (in_combat_stance(world, id)) enter_aim_mode(kernel, world, anims);
        else if (draw_when_holstered) do_anim(kernel, world, anims, id, kActionRaise, kDirCurrent);
        return;
    }
    if (aim.turns != 0) return;
    const int current = npc_dir(world, id);
    const Item* npc = world.get(id);
    if (!npc) return;
    const World::Point centre = npc_centre(world, *npc);
    // With precise aim, the target the stick points at on screen: the
    // crosshair points at it on the ground, the NPC faces it in the direction
    // find_target sees it in, and its shots take it first. Otherwise the
    // crosshair goes where the stick points, at the muzzle's height.
    const ObjId previous = aim.stick_target;
    aim.stick_target = world.precise_aim() ? stick_pick(world, anims, screen_deg) : 0;
    const Item* target = aim.stick_target ? world.get(aim.stick_target) : nullptr;
    if (target) {
        const World::Point a = aim_point(world, id, aim.stick_target);
        const double deg = std::atan2(static_cast<std::int16_t>(a.y - centre.y), static_cast<std::int16_t>(a.x - centre.x)) *
                           180.0 / 3.14159265358979;
        aim.angle = static_cast<int>(std::lround(wrap_degrees(deg))) % 360;
    } else {
        aim.angle = world_angle_of_screen(screen_deg);
    }
    // Placed again at every call, not only when the angle changes: the NPC
    // moving while aiming (a strafe with the left stick) carries the crosshair
    // along, instead of leaving it where it was and turning round it.
    place_crosshair(world, anims);
    const ScreenSprite* cross = world.state.screen_sprites.get(aim.crosshair);
    if (!cross) return;
    const int wanted = target ? closest_direction_in_range(npc->x, npc->y, target->x, target->y, 16, 0, 15)
                              : direction_16(centre.x, centre.y, cross->x, cross->y);
    aim.stick_turn_pending = false;
    if (wanted == current) {
        // Another target in the same direction: marked at once.
        if (aim.stick_target != previous && world.state.target_designation)
            search_after_turn(kernel, world, anims, current);
        return;
    }
    if (actor_busy(kernel, id)) {
        // A strafe forward or backward (the left stick's Alt + up / down)
        // keeps him busy step after step, each step going by his own
        // direction: turned only once free, he would back on towards an aim
        // swung behind him, facing away from it. The aim turns the step as it
        // goes instead, as the arrows turn a busy animation (1148:1624).
        ActorAnimProcess* anim = current_anim(kernel, id);
        if (!anim || !in(anim->action(), {2, 0x24, 0x2C, 0x2D})) {
            // The turn waits (finish_stick_turn, if the stick is let go first).
            aim.stick_turn_pending = true;
            return;
        }
        anim->set_direction(wanted);
        if (npc_dir(world, id) == current) return;  // 8 directions: already the nearest
        if (world.state.target_designation) search_after_turn(kernel, world, anims, npc_dir(world, id));
        return;
    }
    do_anim(kernel, world, anims, id, kneeling(world, id) ? 0x2E : 4, wanted);
    if (world.state.target_designation) search_after_turn(kernel, world, anims, wanted);
}

// @orig none: port-only directional aiming
void finish_stick_turn(Kernel& kernel, World& world, const AnimDat& anims) {
    GameState::Aim& aim = world.state.aim;
    if (!aim.stick_turn_pending) return;
    const ObjId id = world.state.controlled_npc;
    const Item* npc = world.get(id);
    if (!aim.active || aim.no_stand || !npc) {
        aim.stick_turn_pending = false;
        return;
    }
    if (aim.turns != 0 || actor_busy(kernel, id)) return;
    aim.stick_turn_pending = false;
    // The direction aim_at_angle gave: the target the stick picked, or the
    // crosshair.
    const Item* target = aim.stick_target ? world.get(aim.stick_target) : nullptr;
    const ScreenSprite* cross = world.state.screen_sprites.get(aim.crosshair);
    if (!target && !cross) return;
    const World::Point centre = npc_centre(world, *npc);
    const int wanted = target ? closest_direction_in_range(npc->x, npc->y, target->x, target->y, 16, 0, 15)
                              : direction_16(centre.x, centre.y, cross->x, cross->y);
    if (wanted == npc_dir(world, id)) return;
    do_anim(kernel, world, anims, id, kneeling(world, id) ? 0x2E : 4, wanted);
    if (world.state.target_designation) search_after_turn(kernel, world, anims, wanted);
}

// @orig none: port-only directional aiming
void drop_stick_crosshair(World& world) {
    GameState::Aim& aim = world.state.aim;
    // The stick let go: a turret's shots no longer prefer what it picked.
    if (aim.no_stand) aim.stick_target = 0;
    if (aim.active || aim.crosshair == -1) return;
    world.state.screen_sprites.remove(aim.crosshair);
    aim.crosshair = -1;
}

std::optional<World::Point> crosshair_aim(const World& world, int z) {
    const ScreenSprite* cross = world.state.screen_sprites.get(world.state.aim.crosshair);
    if (!cross) return std::nullopt;
    return World::Point{cross->x, cross->y, z & 0xFF};
}

// @orig 1148:04A5
// No Regret (1148:04A5): the marker takes frames style * 6 .. + 5 (DS:2FC2).
void designate(Kernel& kernel, World& world, const AnimDat& anims, ObjId target) {
    GameState::Aim& aim = world.state.aim;
    if (!world.state.target_designation || aim.target == target) return;
    if (target == 0) aim.marked_dir = 0x10;
    aim.target = 0;
    if (aim.marker_pid != 0) {
        world.state.screen_sprites.remove(aim.marker);
        aim.marker = -1;
        if (Process* marker = kernel.get(aim.marker_pid)) marker->terminate();
    } else if (aim.marker != -1) {
        world.state.screen_sprites.remove(aim.marker);
        aim.marker = -1;
    }
    if (target == 0) return;
    const ObjId npc = world.state.controlled_npc;
    const int dir = npc_dir(world, npc);
    // The original quirk (a new target in an unchanged direction stays
    // unmarked) is left out with precise aim: the marker always shows the
    // target the shot goes to.
    if (aim.marked_dir == dir && !world.precise_aim()) return;
    aim.checked_at = kernel.ticks();
    const Item* item = world.get(target);
    if (item && fire_distance(world, anims, npc, target, dir) != 0) {
        // No Regret (1148:06C1): frames of the marker's style, 6 a style.
        const int first = world.remorse() ? 0 : world.state.marker_style * 6;
        create_sprite(kernel, world, SpriteProcess::kTargetMarker, first, first + 5, 10,
                      marker_place(world, target, item->x, item->y, item->z & 0xFF));
        aim.target = target;
    }
    aim.marked_dir = dir;
}

// @orig 1148:041C
void redesignate(Kernel& kernel, World& world, const AnimDat& anims) {
    if (!world.state.target_designation) return;
    if (world.state.aim.target != 0) designate(kernel, world, anims, 0);
    if (!world.state.aim.active) return;
    const ObjId found = target_in(world, anims, npc_dir(world, world.state.controlled_npc));
    if (found != 0 && markable(world, found)) designate(kernel, world, anims, found);
}

// @orig 1148:033F
void check_designation(Kernel& kernel, World& world, const AnimDat& anims) {
    GameState::Aim& aim = world.state.aim;
    if (!world.state.target_designation) {
        designate(kernel, world, anims, 0);
        return;
    }
    if (!aim.active) return;
    const std::uint32_t now = kernel.ticks();
    if (now < aim.checked_at + kRecheckTicks) return;
    aim.checked_at = now;
    const ObjId found = target_in(world, anims, npc_dir(world, world.state.controlled_npc));
    if (found == 0) designate(kernel, world, anims, 0);
    else if (found != aim.target && markable(world, found)) designate(kernel, world, anims, found);
}

// @orig 10B0:1575 1148:04A5
// No Regret (1148:04A5): the same as No Remorse here.
void designated_target_moved(Kernel& kernel, World& world, const AnimDat& anims, ObjId target, std::int32_t x,
                             std::int32_t y, std::int32_t z) {
    const ObjId npc = world.state.controlled_npc;
    if (npc == 0 || !world.get(npc) || world.is_dead(npc)) return;
    const ObjId found = target_in(world, anims, npc_dir(world, npc));
    if (found == target) {
        const World::Point p = marker_place(world, target, x, y, z);
        world.state.screen_sprites.move(world.state.aim.marker, p.x, p.y, static_cast<std::uint8_t>(p.z));
        return;
    }
    designate(kernel, world, anims, found != 0 && markable(world, found) ? found : 0);
}

// @orig 1408:03FD
void DumbTimer::run() {
    const std::uint32_t now = kernel().ticks();
    if (world_.state.aim.timer_at + kRecheckTicks < now) {
        check_designation(kernel(), world_, anims_);
        world_.state.aim.timer_at = now;
    }
}

}  // namespace crusader
