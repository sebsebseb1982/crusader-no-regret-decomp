#include "engine/world/actor_anim.hpp"

#include "core/dtable.hpp"
#include "core/random.hpp"
#include "engine/audio/audio.hpp"
#include "engine/world/activity.hpp"
#include "engine/world/aim_mode.hpp"
#include "engine/world/attack.hpp"
#include "engine/world/collision.hpp"
#include "engine/world/enemy_moves.hpp"
#include "engine/world/gravity.hpp"
#include "engine/world/item_damage.hpp"
#include "engine/world/item_selection.hpp"
#include "engine/world/moving_fire.hpp"
#include "engine/world/sprite_process.hpp"
#include "engine/world/render.hpp"
#include "engine/usecode/item_intrinsics.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace crusader {

namespace {

bool action_fits(const World& world, const AnimDat& anims, std::uint16_t action, ObjId actor, int dir,
                 World::Point& pos) {
    const ActionTest t = test_action(world, anims, actor, action, dir, pos);
    pos = t.end;
    return t.ok;
}

// The actions tried from places ahead and behind when they do not fit (016F);
// No Regret adds the kneeling roll 0x35 and the steps aside 0x1B..0x1D.
bool is_roll(const World& world, std::uint16_t action) {
    if (action == 0x17 || action == 0x18 || action == 0x3D || action == 0x3E) return true;
    return !world.remorse() && (action == 0x35 || (action >= 0x1B && action <= 0x1D));
}
// @orig none: analogue movement
SweepResult slide_along_wall(const World& world, const Item& item, const World::Point& start,
                             const World::Point& target, SweepResult blocked) {
    if (start.z != target.z || blocked.off_map) return blocked;
    // The step-up trial can return the collision from a raised position. Find
    // the face at the actor's actual level before keeping the tangential step.
    const auto contact = sweep(world, item.shape, item.id, start, target, kSweepNoGround);
    if (!contact.blocker || contact.off_map) return blocked;

    const int dx = target.x - start.x, dy = target.y - start.y;
    int best_progress = 0;
    for (const auto& end : {
             World::Point{contact.end.x, target.y, start.z},
             World::Point{target.x, contact.end.y, start.z},
             World::Point{start.x, target.y, start.z},
             World::Point{target.x, start.y, start.z}}) {
        const int progress = (end.x - start.x) * dx + (end.y - start.y) * dy;
        if (progress <= best_progress) continue;
        auto slide = try_move(world, item.id, start, end, kSweepSupportOnly | kSweepStepUp);
        if (!slide.ok) continue;
        best_progress = progress;
        blocked = std::move(slide);
    }
    return blocked;
}

// No Regret (1168:21B8, 23D3, 1E63): the controlled NPC skips frames at frame
// skip 3 only. No Remorse (1158:1A3B) also applies the rule of any NPC to it.
bool skips_frames(const World& world, ObjId actor, const Item& item) {
    if (actor == world.state.controlled_npc && (world.state.frameskip == 3 || !world.remorse())) {
        return world.state.frameskip == 3;
    }
    return world.state.frameskip >= 2 || !world.is_partly_on_screen(item);
}

// The actions that the controlled NPC tests before playing them (016F); No
// Regret adds 5, 0x1B..0x1D and 0x33..0x35.
// @orig 1168:0174
bool tested_at_start(const World& world, std::uint16_t action) {
    switch (action) {
    case 1: case 2: case 3: case 0x17: case 0x18: case 0x22: case 0x23: case 0x24: case 0x26: case 0x2C:
    case 0x2D: case 0x30: case 0x31: case 0x3D: case 0x3E:
        return true;
    case 5: case 0x1B: case 0x1C: case 0x1D: case 0x33: case 0x34: case 0x35:
        return !world.remorse();
    default:
        return false;
    }
}

}  // namespace

// @orig none: analogue movement
bool forward_locomotion(std::uint16_t action) {
    switch (action) {
        case 1: case 3: case 0x22: case 0x23: case 0x26: case 0x30: case 0x31: return true;
        default: return false;
    }
}

// @orig none: analogue movement
bool holstering(std::uint16_t action) {
    return action == static_cast<std::uint16_t>(ActorAction::kHolsterPistol) ||
           action == static_cast<std::uint16_t>(ActorAction::kHolsterLongGun);
}

// @orig none: analogue movement
bool is_roll(std::uint16_t action) {
    return action == static_cast<std::uint16_t>(ActorAction::kFrontRoll) ||
           action == 0x17 || action == 0x18 || action == 0x3D || action == 0x3E;
}

// @orig none: analogue movement
bool carries_player_heading(std::uint16_t action) {
    return is_roll(action) || holstering(action) || action == 0x28 ||
           action == static_cast<std::uint16_t>(ActorAction::kRiseFromKneeling) ||
           action == static_cast<std::uint16_t>(ActorAction::kElectricShock) ||
           action == 0x38 || action == 0x3A || action == 0x3B;
}

// ANIMPRIM.C 016F, for the controlled NPC: the action is tried from where it
// stands. A roll (is_roll) that does not fit is tried from 16, 32 and 48
// units ahead and behind (in that order, where a walking move gets there);
// the actor moves to the first place it fits from. Else the first of those
// places from which it would roll more than 48 units is taken (the reach is
// measured from that place, 10E0:0098), else the action becomes 0x2E. A walk
// or run is tried from 16 to 80 units to either side (left first, DS:2A42);
// without a place, the action becomes 0x40 (nothing, shape 1398), 0x2E
// (kneeling), 4 with the aim mode (after an action other than standing,
// walking, 0x3A, 0xB, 0x10) or 0, remapped for the weapon.
// No Regret (1168:0174): the place a roll would go far enough from is
// reached at once (10B0:1989: out of the world and back at it, with no
// contact events), and with none the action becomes 0x2F kneeling, else 0x25
// (not remapped); a walk also takes the first side place from which it would
// go more than 48 units, the same way, before falling back.
// @orig 1168:0174
std::uint16_t fit_start(Kernel& kernel, World& world, const AnimDat& anims, ObjId actor, std::uint16_t action,
                        int dir) {
    const Item* item = world.get(actor);
    const AnimAction* a = item ? anims.action(item->shape, action) : nullptr;
    if (!a) return action;
    const bool regret = !world.remorse();
    // Analogue strides sweep the requested path frame by frame. The native
    // eight-way pretest would otherwise shunt the player sideways from it.
    if (actor == 1 && world.state.controlled_npc == 1 && world.player_steering() && steers(world, action))
        return action;
    const World::Point start{item->x, item->y, item->z};
    const auto offset = [&](int d, int distance) {
        return World::Point{start.x + kDirectionDx[d] * distance, start.y + kDirectionDy[d] * distance, start.z};
    };
    const auto move = [&](const SweepResult& r) {
        leave_surface(kernel, world, actor);
        finish_move(world, actor, r);
    };
    const auto teleport = [&](const World::Point& p) {  // 10B0:1989
        world.push(actor);
        world.pop_to_coords(p.x, p.y, p.z);
    };
    const auto reach_from = [](const World::Point& from, const World::Point& to) {  // 10E0:0098
        return std::max(std::abs(from.x - to.x), std::abs(from.y - to.y));
    };
    const auto kneeling = [&] {
        const auto record = world.npc_record(actor);
        return !record.empty() && (record[npc::kFlags13] & 0x04);
    };
    World::Point at = start;
    if (action_fits(world, anims, action, actor, dir, at)) return action;
    if (is_roll(world, action)) {
        int reach[7] = {};
        World::Point places[7] = {};
        for (int i = 1; i < 7; ++i) {
            const int d = (i & 1) ? dir : (dir + 8) & 0xF;
            const World::Point there = offset(d, ((i + 1) / 2) << 4);
            const SweepResult r = try_move(world, actor, start, there, kSweepSupportOnly);
            if (!r.ok) continue;
            at = there;
            if (action_fits(world, anims, action, actor, dir, at)) {
                move(r);
                return action;
            }
            reach[i] = reach_from(there, at);
            places[i] = there;
        }
        for (int i = 1; i < 7; ++i) {
            if (reach[i] <= 48) continue;
            if (regret) {
                teleport(places[i]);
            } else {
                const int d = (i & 1) ? dir : (dir + 8) & 0xF;
                move(try_move(world, actor, start, offset(d, ((i + 1) / 2) << 4), kSweepSupportOnly));
            }
            return action;
        }
        if (regret) return kneeling() ? 0x2F : 0x25;
        return 0x2E;
    }
    // DS:2A42 (No Regret DS:3314): 16, 16, 32, 32, 48, 48, 64, 64, 80, 80.
    int reach[10] = {};
    World::Point places[10] = {};
    for (int j = 0; j < 10; ++j) {
        const int side = (dir + ((j & 1) ? 4 : 12)) & 0xF;
        const World::Point there = offset(side, (j / 2 + 1) * 16);
        const SweepResult r = try_move(world, actor, start, there, kSweepSupportOnly);
        if (!r.ok) continue;
        at = there;
        if (action_fits(world, anims, action, actor, dir, at)) {
            move(r);
            return action;
        }
        reach[j] = reach_from(there, at);
        places[j] = there;
    }
    if (item->shape == 1398) return 0x40;
    if (regret) {
        for (int j = 0; j < 10; ++j) {
            if (reach[j] <= 48) continue;
            teleport(places[j]);
            return action;
        }
    }
    std::uint16_t fallback = 0;
    if (kneeling()) {
        fallback = 0x2E;
    } else if (in_combat_stance(world, actor)) {
        enter_aim_mode(kernel, world, anims);
        fallback = 4;
    }
    return remap_action(world, actor, fallback);
}

namespace {

// No Regret's "BoboBoomer" (1170:0000, run 1170:008E, type 0x264): ten
// explosions of fire type 4 around the point where shape 0x5B1 died, each
// within 7 x 16 of it on x and y (UCMachine::I_rndRange, x first), with the
// splash damage of fire type 4 when it has some, 5 to 19 ticks apart.
class BoboBoomerProcess : public Process {
public:
    static constexpr std::uint16_t kType = 0x264;
    BoboBoomerProcess(World& world, const AnimDat& anims, World::Point at) : world_(world), anims_(anims), at_(at) {
        set_type(kType);
    }

protected:
    void run() override {
        const int dx = random_between(world_.state.random_state, -7, 7) * 16;
        const int dy = random_between(world_.state.random_state, -7, 7) * 16;
        const World::Point at{at_.x + dx, at_.y + dy, at_.z};
        impact_sprite(kernel(), world_, 4, at);
        const dtable::FireType* ft = dtable::fire_type(4);
        const int radius = ft ? ft->splash() : 0;
        const int damage = ft ? random_between(world_.state.random_state, static_cast<std::int16_t>(ft->min_damage()),
                                               static_cast<std::int16_t>(ft->max_damage()))
                              : 0;
        if (radius != 0) splash_damage(kernel(), world_, anims_, at, radius, damage, 4, 0, 0);
        if (world_.hooks().shot_landed) world_.hooks().shot_landed(0, at.x, at.y, at.z, 4);
        if (++count_ > 9) {
            terminate();
            return;
        }
        sleep(static_cast<std::uint32_t>(crt_rand_below(world_.state.crt_rand_state, 15) + 5));
    }

private:
    World& world_;
    const AnimDat& anims_;
    World::Point at_;
    int count_ = 0;
};

// A cry of the NPC from one of two tables (record +0x78 bit 2: the second).
int cry_from(World& world, std::span<const std::uint8_t> record, std::span<const int> man, std::span<const int> woman) {
    const std::span<const int> table = (record[npc::kStance] & 0x04) ? woman : man;
    return table[static_cast<std::size_t>(crt_rand_below(world.state.crt_rand_state, static_cast<int>(table.size())))];
}

// No Regret's sounds and events of the special frames (1170:03C7): tables
// DS:3368..33A0. Only the burning (0x576) waits for its cries to end.
void special_frame_regret(Kernel& kernel, World& world, const AnimDat& anims, ObjId actor, const Item& item,
                          std::span<const std::uint8_t> r) {
    Audio* audio = world.audio();
    auto play = [&](int sfx) {
        if (audio) audio->sources.play(world, sfx, actor);
    };
    switch (item.shape) {
    case 0x596: {
        static constexpr int kMan[] = {0x213, 0x214}, kWoman[] = {0x212, 0x211};
        play(cry_from(world, r, kMan, kWoman));
        return;
    }
    case 0x576: {  // with violence on (UCMachine::I_true 0x06D)
        if (!world.state.violence) return;
        static constexpr int kMan[] = {0x24F, 0x250, 0x201, 0x200}, kWoman[] = {0x3D, 0x77, 0x210};
        const bool woman = r[npc::kStance] & 0x04;
        const std::span<const int> table = woman ? std::span<const int>(kWoman) : std::span<const int>(kMan);
        const int sfx = cry_from(world, r, kMan, kWoman);
        for (const int s : table) {
            if (audio && audio->sources.is_playing(s, actor)) return;
        }
        play(sfx);
        return;
    }
    case 0x385:  // robots dying: a large explosion with splash damage, which they survive
    case 0x4E6:
        explode(kernel, world, anims, actor, 2, false, true);
        if (Item* i = world.get(actor)) i->flags &= static_cast<std::uint16_t>(~0x0140);
        return;
    case 0x278:
    case 0x656: {
        static constexpr int kMan[] = {0x20B, 0x20C, 0x20D}, kWoman[] = {0x20E, 0x20F};
        play(cry_from(world, r, kMan, kWoman));
        return;
    }
    case 0x5D6: {
        static constexpr int kMan[] = {0x21B, 0x21A, 0x21C}, kWoman[] = {0x21D, 0x215};
        play(cry_from(world, r, kMan, kWoman));
        return;
    }
    case 0x62D: {
        static constexpr int kMan[] = {0x217, 0x218}, kWoman[] = {0x219, 0x216};
        play(cry_from(world, r, kMan, kWoman));
        return;
    }
    case 0x58F:
    case 0x59C: {
        static constexpr int kScreams[] = {0xD9, 0xDA};
        play(kScreams[crt_rand_below(world.state.crt_rand_state, 2)]);
        return;
    }
    case 0x5B1:
        kernel.add(std::make_unique<BoboBoomerProcess>(world, anims, World::Point{item.x, item.y, item.z & 0xFF}));
        return;
    default:
        return;
    }
}

}  // namespace

// @orig 1170:03C7 1170:0000 1170:008E
void special_frame(Kernel& kernel, World& world, const AnimDat& anims, ObjId actor) {
    const Item* item = world.get(actor);
    const auto r = world.npc_record(actor);
    if (!item || r.empty()) return;
    const int last = r[npc::kLastAnim] | r[npc::kLastAnim + 1] << 8;
    if (last == 0x1E || last == 0x1F) {
        // Looking aside: seeing the controlled NPC, the NPC takes activity
        // 10 one time in four, else attacks (5).
        if (sees_controlled(world, anims, actor, true)) {
            set_activity(kernel, world, anims, actor, random_range(world.state.random_state, 4) == 0 ? 10 : 5);
        }
        return;
    }
    if (!world.remorse()) {
        special_frame_regret(kernel, world, anims, actor, *item, r);
        return;
    }
    switch (item->shape) {
    case 0x385:  // robots 901 and 1254, dying: a large explosion with splash damage, which they survive
    case 0x4E6:
        explode(kernel, world, anims, actor, 2, false, true);
        if (Item* i = world.get(actor)) i->flags &= static_cast<std::uint16_t>(~0x0140);
        return;
    case 0x576:  // the burning and the electrocuted: a scream, unless one plays
    case 0x596: {
        // DS:2B12 (record +0x78 bit 2 clear) and DS:2B1A.
        static constexpr int kScreams[] = {101, 102, 103};
        static constexpr int kOtherScreams[] = {11, 10};
        const bool other = r[npc::kStance] & 0x04;
        const std::span<const int> table = other ? std::span<const int>(kOtherScreams) : std::span<const int>(kScreams);
        const int sfx = table[static_cast<std::size_t>(crt_rand_below(world.state.crt_rand_state, static_cast<int>(table.size())))];
        Audio* audio = world.audio();
        if (!audio) return;
        for (const int s : table) {
            if (audio->sources.is_playing(s, actor)) return;
        }
        audio->sources.play(world, sfx, actor);
        return;
    }
    default:
        return;
    }
}

// No Regret's process is 3 bytes longer: a new byte +0x42 (cleared here) and
// word +0x4B (face_target); the fields from +0x42 on move by one.
// @orig 1168:0000
ActorAnimProcess::ActorAnimProcess(World& world, const AnimDat& anims, ObjId actor, std::uint16_t action, int dir,
                                   Pid previous)
    : world_(world), anims_(anims), action_(action), dir_(dir), previous_(previous) {
    set_owner(actor);
    set_type(kType);
    // ANIMPRIM.C 0000: the action's flags are read when the process is made.
    const Item* item = world.get(actor);
    const AnimAction* a = item ? anims.action(item->shape, action) : nullptr;
    destroys_actor_ = a && a->destroys_actor();
}

void ActorAnimProcess::on_added() {
    if (previous_ != 0) wait_for(previous_);
}

// @orig 1168:3AE0
void ActorAnimProcess::set_direction(int dir) {
    // ANIMPRIM.C 31DA: the codes 0x10..0x12 start from the actor's direction;
    // 8-direction actions use even directions and turn by 2.
    const Item* item = world_.get(owner());
    const AnimAction* a = item ? anims_.action(item->shape, action_) : nullptr;
    const bool sixteen = a && a->sixteen_directions();
    int d = (dir >= kDirCurrent) ? world_.npc_direction(owner()) : dir;
    if (!sixteen) {
        if (d & 1) d = (d - 1) & 0xF;
        if (dir == kDirTurnRight) d = (d + 2) & 0xF;
        else if (dir == kDirTurnLeft) d = (d - 2) & 0xF;
    } else if (dir == kDirTurnRight) {
        d = (d + 1) & 0xF;
    } else if (dir == kDirTurnLeft) {
        d = (d - 1) & 0xF;
    }
    dir_ = d;
    if (auto record = world_.npc_record(owner()); !record.empty()) record[npc::kDirection] = static_cast<std::uint8_t>(d);
}

// @orig 1168:0174
const AnimAction* ActorAnimProcess::start() {
    // ANIMPRIM.C 016F / 17B2.
    const int prior_direction = world_.npc_direction(owner()) & 15;
    const bool starts_facing_current = dir_ == kDirCurrent || dir_ == prior_direction;
    set_direction(dir_);
    if (!steering_ && world_.free_player_movement() && owner() == 1 && world_.state.controlled_npc == 1 &&
        carries_player_heading(action_)) {
        if (const auto heading = world_.player_action_heading()) {
            const float angle = starts_facing_current ? *heading
                : float(dir_) + std::remainder(*heading - float(prior_direction), 16.0f);
            lock_heading(std::remainder(angle, 16.0f));
        }
    }
    auto record = world_.npc_record(owner());
    if (record.empty()) return nullptr;
    if (!steering_ && owner() == world_.state.controlled_npc && tested_at_start(world_, action_) && !(record[npc::kCombatFlags] & 0x20)) {
        action_ = fit_start(kernel(), world_, anims_, owner(), action_, dir_);
        if (action_ >= 0x40) return nullptr;
    }
    const Item* item = world_.get(owner());
    const AnimAction* found = item ? anims_.action(item->shape, action_) : nullptr;
    if (!found || found->frame_count() == 0) return nullptr;
    const AnimAction& a = *found;
    destroys_actor_ = a.destroys_actor();
    std::uint8_t& index = record[npc::kAnimFrame];
    const std::uint8_t flags = a.flags();
    const auto count = static_cast<std::uint8_t>(a.frame_count());
    const std::uint16_t last = static_cast<std::uint16_t>(record[npc::kLastAnim] | record[npc::kLastAnim + 1] << 8);
    if (flags & 0x01) {
        // Looping: start mid-cycle, or where the previous half stride ended.
        if (!(record[npc::kAnimFlags] & 0x04)) index = count >> 1;
        else index = (flags & 0x04) ? static_cast<std::uint8_t>(count - 1) : 0;
    } else if ((flags & 0x04) && last == action_) {
        index = skips_frames(world_, owner(), *item) ? 2 : 1;
    } else {
        index = 0;
    }
    record[npc::kLastAnim] = static_cast<std::uint8_t>(action_);
    record[npc::kLastAnim + 1] = static_cast<std::uint8_t>(action_ >> 8);
    // The controlled NPC is in combat while it plays a combat action
    // (NPC_10f0_3183 / Actor::I_clrInCombat, which does nothing more for it):
    // this is what shows its weapon (WPNOVLAY.DAT, DLIST.C).
    if (owner() == world_.state.controlled_npc) {
        const bool holstered_run = owner() == 1 && world_.free_player_movement() &&
                                  (action_ == 3 || action_ == 0x26);
        if (in_combat_stance(world_, owner()) && !holstered_run) record[npc::kCombatFlags] |= 0x08;
        else record[npc::kCombatFlags] &= static_cast<std::uint8_t>(~0x08);
    }
    return found;
}

// @orig 11E8:17DB
const ActorAnimProcess* ActorAnimProcess::next_queued() const {
    const ActorAnimProcess* next = nullptr;
    kernel().for_each_process([&](const Process& p) {
        auto* anim = dynamic_cast<const ActorAnimProcess*>(&p);
        if (anim && anim->owner() == owner() && anim->previous() == pid()) next = anim;
    });
    return next;
}

// @orig 1168:1FCD 1168:373F
void ActorAnimProcess::run() {
    // ANIMPRIM.C 1908: out of the fast area the animation waits, without
    // sleeping, for the actor to come back (Item_I_inFastArea). Played out
    // there, its steps found no floor (the glob items only exist in the fast
    // area): a guard shot out of it stumbled on the first frame of its death
    // and stayed standing for good (TEST15, docs/bugs.md).
    const Item* item = world_.get(owner());
    const bool forward_roll = owner() == 1 && world_.free_player_movement() &&
                              action_ == static_cast<std::uint16_t>(ActorAction::kFrontRoll) && !world_.remorse();
    if (!item) {
        terminate();
        return;
    }
    if (forward_roll && started_ && world_.npc_word(owner(), npc::kLastAnim) != action_) {
        // The last roll frame has already displayed the landing stance.
        terminate();
        return;
    }
    if (!(item->flags & kItemFastArea)) return;
    // ANIMPRIM.C 1908: nothing happens while the actor falls.
    if (auto r = world_.npc_record(owner()); !r.empty() && (r[npc::kAnimFlags] & 0x02)) {
        sleep(1);
        return;
    }
    bool skipped_frames = false;
    if (!step(skips_frames(world_, owner(), *item), skipped_frames)) {
        // A blocked step fails the process (vfunc +0x2C, 1158:2F21).
        if (blocked_) fail();
        else terminate();
        return;
    }
    item = world_.get(owner());
    const AnimAction* a = item ? anims_.action(item->shape, action_) : nullptr;
    if (forward_roll && a && item->shape == 1 && !world_.is_dead(owner())) {
        const auto record = world_.npc_record(owner());
        if (!(record[npc::kAnimFlags] & 0x02) && std::size_t{record[npc::kAnimFrame]} + 1 == a->frame_count()) {
            const auto kneel = static_cast<std::uint16_t>(ActorAction::kKneelingPistol);
            set_pose(world_, anims_, owner(), remap_action(world_, owner(), kneel));
        }
    }
    sleep((a ? std::max<std::uint8_t>(a->ticks_per_frame(), 1) : 1) * (skipped_frames ? 2 : 1));
}

// @orig 1168:1FCD
bool ActorAnimProcess::step(bool skip_frames, bool& skipped_frames) {
    skipped_frames = false;
    Item* item = world_.get(owner());
    if (!item) return false;
    auto record = world_.npc_record(owner());
    if (record.empty()) return false;
    const bool first = !started_;
    if (first) {
        started_ = true;
        if (!start()) return false;
        item = world_.get(owner());
        if (!item) return false;
    }
    if (face_target_ != 0 && (action_ == 8 || action_ == 0xD)) {  // 1168:20F3
        const Item* t = world_.get(face_target_);
        if (!t || closest_direction_in_range(item->x, item->y, t->x, t->y, 16, 0, 15) != dir_) return false;
        face_target_ = 0;
    }
    const AnimAction* a = anims_.action(item->shape, action_);
    if (!a || a->frame_count() == 0) return false;
    const std::uint8_t flags = a->flags();
    const int count = static_cast<int>(a->frame_count());
    int index = record[npc::kAnimFrame] + (first ? 0 : 1);
    const AnimFrame* intermediate = nullptr;
    if (skip_frames) {
        if (first) {
            if (index == 2) {
                intermediate = a->frame(dir_, 1);
                skipped_frames = intermediate != nullptr;
            }
        } else {
            // US 1158:1906: two frames at once unless the current frame is one
            // of the last two, so the skip never passes the last frame. Testing
            // the frame after it instead went from count - 2 to count: an
            // 11-frame death off screen stopped one frame short, without its
            // calledFromAnim event (no NPCDEATH: no body, no death triggers).
            const int current = index - 1;
            if (current != count - 1 && current != count - 2 && action_ != 58 && !world_.state.avatar_in_stasis) {
                index = current + 2;
                intermediate = a->frame(dir_, static_cast<std::size_t>(index - 1));
                skipped_frames = intermediate != nullptr;
            }
        }
    }

    // ANIMPRIM.C 1908: half strides of looping actions.
    if (flags & 0x01) {
        std::uint8_t& anim_flags = record[npc::kAnimFlags];
        if (!(anim_flags & 0x04)) {
            if ((flags & 0x04) && index == count - 1) {
                const ActorAnimProcess* next = next_queued();
                if (!next || next->action() != action_) {
                    anim_flags |= 0x04;
                    return false;
                }
            }
        } else {
            if (((index == count / 2 || (skipped_frames && index == count / 2 - 1)) && count != 3) ||
                (index == 2 && count == 3)) {
                anim_flags &= ~0x04;
                return false;
            }
            if (index == count) index = (flags & 0x04) ? 1 : 0;
        }
    }
    if (index >= count) {
        if (count != 1) record[npc::kAnimFlags] |= 0x04;
        return false;
    }
    record[npc::kAnimFrame] = static_cast<std::uint8_t>(index);

    const AnimFrame* f = a->frame(dir_, static_cast<std::size_t>(index));
    if (!f) return false;

    // ANIMPRIM.C 1908: the frame's step. A blocked step normally ends the
    // animation (+0x3C, the process fails) before the frame shows; an
    // unstoppable action (flag 0x08) plays its remaining frames in place (+0x3B).
    const World::Point start{item->x, item->y, item->z};
    World::Point reached = start;
    const int move_dir = a->turned() ? (dir_ + 4) & 0xF : dir_;
    int distance = f->distance + (intermediate ? intermediate->distance : 0);
    if (distance > 255) distance -= 512;
    else if (distance < -256) distance += 512;
    int delta_z = f->delta_z + (intermediate ? intermediate->delta_z : 0);
    if (delta_z > 127) delta_z -= 256;
    else if (delta_z < -128) delta_z += 256;
    const int d = distance * 2;
    int dx = kDirectionDx[move_dir] * d, dy = kDirectionDy[move_dir] * d;
    const bool live_walk = owner() == 1 && world_.state.controlled_npc == 1 && steers(world_, action_) &&
                           world_.player_steering().has_value();
    auto* steer = in_place_ ? nullptr : steering_ ? &*steering_ : live_walk ? &*world_.player_steering() : nullptr;
    float requested_x = 0, requested_y = 0;
    if (steer) {
        const float heading = std::fmod(steer->heading + 16.0f, 16.0f);
        const int spacing = a->sixteen_directions() ? 1 : 2;
        const int lower = static_cast<int>(heading / spacing) * spacing;
        const int upper = (lower + spacing) & 15;
        const auto stride = [&](int direction) {
            const int movement = a->turned() ? (direction + 4) & 15 : direction;
            int length = a->frame(direction, static_cast<std::size_t>(index))->distance;
            if (intermediate) length += a->frame(direction, static_cast<std::size_t>(index - 1))->distance;
            return 2.0f * length * std::hypot(float(kDirectionDx[movement]), float(kDirectionDy[movement]));
        };
        const float magnitude = std::lerp(stride(lower), stride(upper), (heading - lower) / spacing);
        const float radians = (heading + (a->turned() ? 4.0f : 0.0f)) * (std::numbers::pi_v<float> / 8.0f);
        requested_x = std::sin(radians) * magnitude + steer->carry_x;
        requested_y = -std::cos(radians) * magnitude + steer->carry_y;
        dx = static_cast<int>(std::lround(requested_x));
        dy = static_cast<int>(std::lround(requested_y));
        if (dx == 0 && dy == 0 && delta_z == 0) {
            steer->carry_x = requested_x;
            steer->carry_y = requested_y;
        }
    }
    if (!in_place_ && (dx != 0 || dy != 0 || delta_z != 0)) {
        World::Point target{item->x + dx, item->y + dy, std::max(0, item->z + delta_z)};
        // In combat, an action flagged 0x80 (shape 0x33C) goes one unit up or
        // down per step towards its target's height (z wraps as a byte).
        if ((flags & 0x80) && in_combat(world_, owner())) {
            const ObjId t = static_cast<ObjId>(record[npc::kTarget] | record[npc::kTarget + 1] << 8);
            if (const Item* ti = t != 0 ? world_.get(t) : nullptr) {
                const int z = item->z & 0xFF, tz = ti->z & 0xFF;
                if (z > tz) target.z = (target.z + 255) & 0xFF;
                else if (z < tz) target.z = (target.z + 1) & 0xFF;
            }
        }
        SweepResult r;
        if (f->ground_check) {
            // Walking move needing support, which may climb steps (ITEM.C 1841
            // in mode 1: a refused step sends no contact events). Refused for
            // lack of ground alone, the step goes over the edge anyway and the
            // fall check below makes the actor stumble.
            r = try_move(world_, owner(), target, kSweepSupportOnly | kSweepStepUp);
            if (!r.ok && live_walk && !r.off_map)
                r = slide_along_wall(world_, *item, start, target, std::move(r));
            if (!r.ok && r.blocker == 0) r = try_move(world_, owner(), target, kSweepNoGround);
        } else {
            // A plain sweep; against an obstacle only the vertical part is kept.
            r = sweep(world_, item->shape, owner(), start, target, kSweepNoGround);
            if (!r.ok && r.blocker != 0) {
                r = sweep(world_, item->shape, owner(), start, {start.x, start.y, target.z}, kSweepNoGround);
            }
        }
        if (r.ok) {
            if (steer) {
                steer->carry_x = requested_x - dx;
                steer->carry_y = requested_y - dy;
            }
            // Moved, leaving what it stood on or carried (ITEM.C 2970), with
            // the contact events (ITEMFIND.C 123A).
            leave_surface(kernel(), world_, owner());
            finish_move(world_, owner(), r);
            item = world_.get(owner());
            if (!item) return false;
            reached = r.end;
        } else if (f->ground_check && (r.blocker == 0 || (live_walk && !r.off_map))) {
            // A free stride blocked by a wall advances in place and retries on
            // the next frame. A step with no support still uses the fall check.
            reached = r.blocker == 0 ? target : start;
        } else if (flags & 0x08) {
            in_place_ = true;
            if (f->ground_check) reached = target;
        } else {
            blocked_ = true;
            // The support under the actor is still checked (flag 0x80 aside).
            if (!(flags & 0x80)) fall_if_unsupported(start, f->ground_check ? target : start);
            return false;
        }
    }

    world_.set_frame(*item, f->frame);
    if (f->mirrored) item->flags |= 0x0020;
    else item->flags &= static_cast<std::uint16_t>(~0x0020);
    const auto play_frame_effects = [&](const AnimFrame& frame) {
        if (frame.sfx != 0) {
            if (Audio* audio = world_.audio()) audio->sources.retrigger(world_, frame.sfx, owner());
        }
        if (frame.event && world_.hooks().start_event) {
            world_.hooks().start_event(owner(), kCalledFromAnimEvent);
            if (!world_.get(owner()) || terminated()) return false;
        }
        if (frame.special) {
            special_frame(kernel(), world_, anims_, owner());
            if (!world_.get(owner()) || terminated()) return false;
        }
        if (frame.fires_weapon() && world_.hooks().fire_weapon) {
            world_.hooks().fire_weapon(owner(), frame.muzzle_a, frame.muzzle_b, frame.muzzle_z, dir_);
            if (!world_.get(owner())) return false;
        }
        return true;
    };
    if (intermediate && !play_frame_effects(*intermediate)) return false;
    if (!play_frame_effects(*f)) return false;
    // ANIMPRIM.C 1908 (US 1158:1906): a fall does not end the animation. It
    // waits for the landing (record +0x77 bit 1, see run) and plays on: a
    // jump down to a lower floor ends standing (frame 0), not on its landing
    // frame (2108). Only the stumble 0x3B, replacing it, ends it.
    if (f->ground_check && fall_if_unsupported(start, reached)) return !terminated();
    return true;
}

// ANIMPRIM.C 3091: when no two opposite quarters of the footprint rest on
// something (ground down to 9 below), the actor stumbles (action 0x3B,
// replacing its animations, unless rolling or kneeling) and falls with the
// step as speed. After a blocked step the support is looked for where the
// actor stayed.
// No Regret (1168:38DE): only the controlled NPC stumbles; any other NPC
// falls straight down (Item::I_fall). The controlled NPC still stands when
// what supports it lies within one half of its footprint (quarters 9, 6, 3
// or 0xC); only the player plays the stumble, not after action 5 either; the
// hurl has gravity 4 (No Remorse: 2).
// @orig 1168:38DE
bool ActorAnimProcess::fall_if_unsupported(const World::Point& from, const World::Point& to) {
    const Item* item = world_.get(owner());
    if (!item) return false;
    const World::Point& at = blocked_ ? from : to;
    const std::uint8_t mask = support_mask(world_, item->shape, at.x, at.y, at.z, true, owner());
    if (mask & 0x10) return false;
    const bool regret = !world_.remorse();
    if (regret) {
        if (owner() != world_.state.controlled_npc) {
            fall(kernel(), world_, owner());
            return true;
        }
        const auto one_half = [&](std::uint8_t half, std::uint8_t other) { return (mask & half) && !(mask & other); };
        if (one_half(9, 6) || one_half(6, 9) || one_half(3, 0xC) || one_half(0xC, 3)) return false;
    }
    auto record = world_.npc_record(owner());
    const std::uint16_t last =
        record.empty() ? 0 : static_cast<std::uint16_t>(record[npc::kLastAnim] | record[npc::kLastAnim + 1] << 8);
    const bool stumbles = !regret || (world_.state.controlled_npc == 1 && last != 5);
    if (stumbles && last != 0x3B && last != 0x3A && last != 0x3D && last != 0x3E && last != 0x17 && last != 0x18) {
        do_anim(kernel(), world_, anims_, owner(), 0x3B, kDirCurrent, 10000, true);
    }
    hurl(kernel(), world_, owner(), to.x - from.x, to.y - from.y, to.z - from.z, regret ? 4 : 2);
    return true;
}

// @orig 1168:336B 1168:0174 1168:1FCD
ActionTest test_action(const World& world, const AnimDat& anims, ObjId actor, std::uint16_t action, int dir,
                       World::Point pos, ObjId goal, std::optional<bool> half) {
    ActionTest out;
    out.end = pos;
    const Item* item = world.get(actor);
    const auto record = world.npc_record(actor);
    const AnimAction* found = item ? anims.action(item->shape, action) : nullptr;
    if (!found || found->frame_count() == 0 || record.empty()) return out;
    const AnimAction& a = *found;
    // ANIMPRIM.C 31DA: 8-direction actions use the even directions.
    dir &= 0xF;
    if (!a.sixteen_directions() && (dir & 1)) dir = (dir - 1) & 0xF;
    const int count = static_cast<int>(a.frame_count());
    const int flags = a.flags();
    const bool second_half = half.value_or(!(record[npc::kAnimFlags] & 0x04));
    int index = 0;
    if (flags & 0x01) index = second_half ? count / 2 : ((flags & 0x04) ? count - 1 : 0);
    else if ((flags & 0x04) && world.npc_word(actor, npc::kLastAnim) == action) index = 1;
    const int move_dir = a.turned() ? (dir + 4) & 0xF : dir;
    const auto done = [&](bool ok) {
        out.ok = ok;
        out.end = pos;
        return out;
    };
    for (int n = 0; n < count; ++n, ++index) {
        if (flags & 0x01) {
            if (second_half) {
                if ((flags & 0x04) && index == count - 1) return done(true);
            } else {
                if ((index == count / 2 && count != 3) || (index == 2 && count == 3)) return done(true);
                if (index == count) index = (flags & 0x04) ? 1 : 0;
            }
        }
        if (index >= count) return done(true);
        const AnimFrame* f = a.frame(dir, static_cast<std::size_t>(index));
        if (!f) return done(false);
        const int d = f->distance * 2;
        const World::Point target{pos.x + kDirectionDx[move_dir] * d, pos.y + kDirectionDy[move_dir] * d,
                                  std::max(0, pos.z + f->delta_z)};
        SweepResult r;
        if (f->ground_check) {
            r = try_move(world, actor, pos, target, kSweepSupportOnly | kSweepStepUp, goal);
            if (!r.ok && r.blocker == 0) r = try_move(world, actor, pos, target, kSweepNoGround, goal);
            if (r.ok) pos = r.end;
        } else {
            World::Point tried = target;
            r = sweep(world, item->shape, actor, pos, tried, kSweepNoGround, 0, goal);
            if (!r.ok && r.blocker != 0) {
                tried = {pos.x, pos.y, target.z};
                r = sweep(world, item->shape, actor, pos, tried, kSweepNoGround, 0, goal);
            }
            pos = tried;
        }
        // +0x49: the goal blocks first; the result gets bit 1 (+0x42).
        if (r.goal_first) out.reached = true;
        if (!r.ok) {
            // Stopped by its goal, the action is over (+0x3D), unless
            // unstoppable; any other blocked step fails it.
            return done(r.goal_first && !(flags & 0x08));
        }
        // ANIMPRIM.C 3091 in test mode: an actor that would stumble fails it.
        if (f->ground_check && !(support_mask(world, item->shape, pos.x, pos.y, pos.z, true, actor) & 0x10)) {
            return done(false);
        }
    }
    return done(true);
}

// CRUSADER_1138_32a8: shows the first frame of `action` in the NPC's direction.
// @orig 1148:40DC
void set_pose(World& w, const AnimDat& anims, ObjId id, std::uint16_t action) {
    Item* item = w.get(id);
    auto r = w.npc_record(id);
    if (!item || r.empty()) return;
    if (const AnimAction* a = anims.action(item->shape, action)) {
        if (const AnimFrame* f = a->frame(w.npc_direction(id), 0)) {
            w.set_frame(*item, f->frame);
            if (f->mirrored) item->flags |= 0x0020;
            else item->flags &= static_cast<std::uint16_t>(~0x0020);
        }
    }
    r[npc::kLastAnim] = static_cast<std::uint8_t>(action);
    r[npc::kLastAnim + 1] = static_cast<std::uint8_t>(action >> 8);
    r[npc::kAnimFrame] = 0;
}

bool actor_busy(const Kernel& kernel, ObjId actor) {
    return kernel.count_processes(actor, ActorAnimProcess::kType) != 0;
}

// @orig 11E8:151D
ActorAnimProcess* current_anim(const Kernel& kernel, ObjId actor) {
    ActorAnimProcess* current = nullptr;
    kernel.for_each_process([&](const Process& p) {
        auto* anim = dynamic_cast<const ActorAnimProcess*>(&p);
        if (anim && anim->owner() == actor && !anim->waiting() && !current) {
            current = const_cast<ActorAnimProcess*>(anim);
        }
    });
    return current;
}

// No Regret (1140:2AB8): an NPC also keeps action 0x27 (DS:2E5C); the map
// where the weapon's actions are not used is 0x19 (on_unarmed_map); and with
// no weapon, or one that keeps its actions (record +0xC), the actions are
// still remapped by the plain table (No Remorse leaves them).
// @orig 1140:2AB8
std::uint16_t remap_action(const World& world, ObjId actor, std::uint16_t action) {
    struct Pair {
        std::uint16_t from, to;
    };
    // DS:2E08 (No Remorse DS:2749).
    static constexpr Pair kPairs[] = {{4, 0x25},    {0xB, 0x10},  {7, 0xC},     {8, 0xD},     {0x2E, 0x2F},
                                      {0x2A, 0x2B}, {0xA, 0xF},   {0x30, 0x31}, {3, 0x31},    {0x22, 0x23},
                                      {0x27, 0x19}, {0x24, 0x2C}, {2, 0x2D}};
    static constexpr std::size_t kUnarmedMapPairs = 6;  // entries of DS:2E40 (No Remorse DS:277F)
    // DS:2E5C (No Remorse: without 0x27).
    static constexpr std::uint16_t kNpcKept[] = {4, 0xB, 7, 8, 0x24, 2, 0x27};
    const auto plain = [&](std::size_t pairs) {
        for (std::size_t i = 0; i < pairs; ++i) {
            if (kPairs[i].from == action) return kPairs[i].to;
        }
        return action;
    };

    if (actor != 1) {
        const auto kept = world.remorse() ? std::end(kNpcKept) - 1 : std::end(kNpcKept);
        if (std::find(std::begin(kNpcKept), kept, action) != kept) return action;
        if (action == 0x30) return 3;
    }
    if (on_unarmed_map(world, actor)) return plain(kUnarmedMapPairs);
    const Item* weapon = world.get(world.active_weapon(actor));
    if (action == 3 && actor == 1 && world.free_player_movement() && !in_combat(world, actor))
        return action;
    if (!weapon || dtable::weapon(weapon->shape).keeps_actions()) {
        return world.remorse() ? action : plain(std::size(kPairs));
    }
    for (const Pair& p : kPairs) {
        if (p.from != action) continue;
        if (action != 8 && action != 0x2A) return p.to;
        const std::uint16_t overlay = dtable::overlay_shape(weapon->shape);
        const bool big = actor == 1 && (overlay == 0x36E || overlay == 0x33B);
        if (action == 8) return big ? 0x36 : 0xD;
        return big ? 0x32 : 0x2B;
    }
    return action;
}

namespace {

// Actor::I_doAnim (NPC.C 10F8:039A), for the controlled NPC: moving actions
// make NPC shots less accurate for a while (see GameState::player_moved_at).
// No Regret adds actions 5, 0x30 and 0x31 to those of No Remorse.
// @orig 10F8:039A
void note_player_movement(World& world, std::uint16_t action, std::uint32_t now) {
    std::uint32_t window = 0;
    std::uint16_t accuracy = 0;
    if (!world.remorse() && (action == 0x05 || action == 0x30 || action == 0x31)) action = 0x03;  // 0x78, 2
    switch (action) {
    case 0x01: case 0x02: window = 0x78; accuracy = 3; break;
    case 0x1C: case 0x1D: window = 0x3C; accuracy = 3; break;
    case 0x28: case 0x29: window = 0x4B; accuracy = 3; break;
    case 0x03: case 0x05: case 0x17: case 0x18: case 0x19: case 0x22: case 0x23: case 0x26: case 0x27:
    case 0x38: case 0x3A: case 0x3D: case 0x3E:
        window = 0x78;
        accuracy = 2;
        break;
    default:
        return;
    }
    world.state.player_moved_at = now;
    world.state.player_move_window = window;
    world.state.player_move_accuracy = accuracy;
}

}  // namespace

namespace {

// DS:16C9: the actions (after the weapon's remapping) that leave the player
// kneeling; any other stands him up. The last five are No Regret's (the
// rolls): No Remorse's table (DS:135F) ends at 0x32.
constexpr std::uint16_t kKneelingActions[] = {0x28, 0x2E, 0x2F, 0x2A, 0x2B, 0x3D, 0x3E, 0x17,
                                              0x18, 0x32, 0x05, 0x33, 0x34, 0x35, 0x1B};
constexpr std::size_t kRemorseKneelingActions = 10;

bool kneeling_action(const World& world, std::uint16_t action) {
    const auto* end = std::begin(kKneelingActions) + (world.remorse() ? kRemorseKneelingActions : std::size(kKneelingActions));
    return std::find(std::begin(kKneelingActions), end, action) != end;
}


}  // namespace

// NPC_10f0_221b / 226d, for the player only: record +0x13 bit 2
// (Actor::I_isKneeling) and the footpad height of his shape, 6 kneeling and
// 10 standing.
// @orig 10F8:24B9 10F8:250B
void set_kneeling(World& world, ObjId actor, std::uint16_t action, bool kneel) {
    const Item* item = world.get(actor);
    auto record = world.npc_record(actor);
    if (!item || record.empty()) return;
    if (actor != 1) {
        // Port addition (enemy_moves.hpp): the same bit for an enemy, whose
        // height is its own (World::footpad_z), not its shape's.
        if (action == EnemyMoves::kKneelDown || action == EnemyMoves::kKneel) record[npc::kFlags13] |= 0x04;
        else if (world.enemy_kneels(actor)) record[npc::kFlags13] &= static_cast<std::uint8_t>(~0x04);
        return;
    }
    world.set_footpad_z(item->shape, kneel ? 6 : 10);
    if (kneel) record[npc::kFlags13] |= 0x04;
    else record[npc::kFlags13] &= static_cast<std::uint8_t>(~0x04);
}

// @orig 10F8:039A
Pid do_anim(Kernel& kernel, World& world, const AnimDat& anims, ObjId actor, std::uint16_t action, int dir,
            std::uint32_t max_queued, bool replace) {
    const Item* item = world.get(actor);
    if (!item || (item->z & 0xFF) == 254) return 0;
    action = remap_action(world, actor, action);
    // NPC.C 10F0:0245: the controlled NPC ends the item selection mode.
    if (actor == world.state.controlled_npc && world.state.selection.active) cancel_selection(world);
    if (world.is_dead(actor)) return 0;
    // NPC_10f0_2315: record +0x77 bit 0x40 (set by NPC_10f0_2335, which
    // nothing calls in this version).
    if (auto r = world.npc_record(actor); !r.empty() && (r[npc::kAnimFlags] & 0x40)) return 0;
    if (!anims.action(item->shape, action)) return 0;
    const std::size_t queued = max_queued == 0 ? (actor_busy(kernel, actor) ? 1 : 0)
                                               : kernel.count_processes(actor, ActorAnimProcess::kType);
    if (max_queued < queued) return 0;
    if (replace) kernel.fail_processes(actor, ActorAnimProcess::kType, 1);

    // The new animation waits for the last one queued (the one no other waits for).
    Pid last = 0;
    std::vector<Pid> queue, followed;
    kernel.for_each_process([&](const Process& p) {
        auto* anim = dynamic_cast<const ActorAnimProcess*>(&p);
        if (!anim || anim->owner() != actor) return;
        queue.push_back(anim->pid());
        if (anim->previous()) followed.push_back(anim->previous());
    });
    for (Pid p : queue) {
        if (std::find(followed.begin(), followed.end(), p) == followed.end()) last = p;
    }
    if (actor == world.state.controlled_npc) note_player_movement(world, action, kernel.ticks());
    // Weapon drawn (record +0x78 bit 1): set by actions 7 and 0xC, cleared by
    // 0xB and 0x10.
    if (auto record = world.npc_record(actor); !record.empty()) {
        if (action == 7 || action == 0xC) record[npc::kStance] |= 0x02;
        else if (action == 0xB || action == 0x10) record[npc::kStance] &= static_cast<std::uint8_t>(~0x02);
    }
    set_kneeling(world, actor, action, kneeling_action(world, action));
    const Pid pid = kernel.add(std::make_unique<ActorAnimProcess>(world, anims, actor, action, dir, last));
    aim_after_do_anim(kernel, world, anims, actor, action, pid);
    return pid;
}

void ActorAnimProcess::mark_turning() {
    turning_ = true;
    ++world_.state.aim.turns;
}

// @orig 1168:3684 1168:3527 1168:35E4
void ActorAnimProcess::on_terminate() {
    // 2DC6: failed by the kernel's fail_all (new game, map switch), the
    // animation does nothing more.
    if (failed() && kernel().failing_all()) return;
    // 2E66: the cleanup.
    const Item* item = world_.get(owner());
    const bool placed = item && (item->z & 0xFF) != 254;
    if (placed && (action_ == 0x22 || action_ == 0x23)) {
        // The start of a run ends on a full stride: the next action starts
        // from the middle of its cycle (record +0x77 bit 2 cleared).
        if (auto r = world_.npc_record(owner()); !r.empty()) r[npc::kAnimFlags] &= static_cast<std::uint8_t>(~0x04);
    }
    if (turning_) {
        if (world_.state.aim.turns != 0) --world_.state.aim.turns;
        if (placed && owner() == world_.state.controlled_npc) enter_aim_mode(kernel(), world_, anims_);
    }
    // 2D09 / 2DC6: an action flagged so (byte 3 bit 7 of ANIM.DAT) destroys
    // the actor, done or failed.
    item = world_.get(owner());
    if (destroys_actor_ && item && (item->z & 0xFF) != 254) destroy_item(kernel(), world_, owner());
}

}  // namespace crusader
