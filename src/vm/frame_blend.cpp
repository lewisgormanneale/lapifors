// Smooth drawing between game ticks (see GameEngine::begin_blend).
//
// The game logic runs at a steady tick rate, as the original did with vsync
// at 60 Hz. A faster screen draws the world part way between the last two
// ticks. Only drawing sees the in-between values: they are written into the
// actors just before the level is queued for drawing and put back straight
// after, so scripts, physics and saved games only ever see ticked values.

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "vm/game_engine.h"

namespace lapifors::vm {

namespace {

// Beyond these a change in one tick is a jump (a teleport, a respawn, a
// camera cut), drawn as it is rather than swept across.
constexpr float kJumpDistance = 256.0f;   // Unreal units in one tick
constexpr std::int32_t kJumpTurn = 16384;  // a quarter turn in one tick

std::int32_t turn_between(std::int32_t from, std::int32_t to) {
    return static_cast<std::int16_t>(static_cast<std::uint16_t>(to - from));  // shortest way round
}

bool far_apart(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz > kJumpDistance * kJumpDistance;
}

}  // namespace

// Where an actor class keeps Location and Rotation (its property slots), so a
// tick's capture does not look them up by name for every actor.
GameEngine::PoseSlots GameEngine::pose_slots(Class* cls) {
    auto [it, fresh] = pose_slots_.try_emplace(cls);
    if (fresh) {
        static const NameId location = intern("Location"), rotation = intern("Rotation");
        if (Property* p = cls->find_property(location)) it->second.location = p->slot;
        if (Property* p = cls->find_property(rotation)) it->second.rotation = p->slot;
    }
    return it->second;
}

void GameEngine::capture_poses() {
    if (!world_ || level_serial_ != pose_serial_) {
        pose_before_.clear();
        pose_now_.clear();
        pose_serial_ = level_serial_;
        view_before_ = view_;
        if (!world_) return;
    }
    pose_before_.swap(pose_now_);
    pose_now_.clear();
    pose_now_.reserve(world_->actors.size());
    for (Object* a : world_->actors) {
        if (!a || !a->cls) continue;
        const PoseSlots slots = pose_slots(a->cls);
        if (slots.location < 0 || slots.rotation < 0 || static_cast<std::size_t>(std::max(slots.location, slots.rotation)) >= a->props.size())
            continue;
        Pose p;
        const Value& l = a->props[static_cast<std::size_t>(slots.location)];
        const Value& r = a->props[static_cast<std::size_t>(slots.rotation)];
        if (l.elems.size() < 3 || r.elems.size() < 3) continue;
        for (std::size_t i = 0; i < 3; ++i) {
            p.location[i] = l.elems[i].as_float();
            p.rotation[i] = r.elems[i].as_int();
        }
        if (auto it = world_->anims.find(a); it != world_->anims.end()) {
            p.sequence = it->second.sequence;
            p.frame = it->second.frame;
        }
        pose_now_.emplace(a, p);
    }
}

void GameEngine::begin_blend(float t) {
    end_blend();
    if (!world_ || t >= 1.0f || pose_serial_ != level_serial_) return;
    t = std::max(t, 0.0f);
    blend_view_ = blended_view(t);
    blending_ = true;
    for (Object* a : world_->actors) {
        if (!a) continue;
        auto now = pose_now_.find(a);
        auto before = pose_before_.find(a);
        if (now == pose_now_.end() || before == pose_before_.end()) continue;
        const Pose& p0 = before->second;
        const Pose& p1 = now->second;
        Value& l = rt_.prop(a, "Location");
        Value& r = rt_.prop(a, "Rotation");
        if (l.elems.size() < 3 || r.elems.size() < 3) continue;
        // Only an actor still where the last tick left it (nothing has moved
        // it since, such as a menu or the dev tools).
        bool same = true;
        for (std::size_t i = 0; i < 3; ++i)
            same = same && l.elems[i].as_float() == p1.location[i] && r.elems[i].as_int() == p1.rotation[i];
        if (!same) continue;
        Pose blended = p1;
        bool changed = false;
        if (p0.location != p1.location && !far_apart(p0.location, p1.location)) {
            for (std::size_t i = 0; i < 3; ++i) blended.location[i] = p0.location[i] + (p1.location[i] - p0.location[i]) * t;
            changed = true;
        }
        if (p0.rotation != p1.rotation) {
            std::array<std::int32_t, 3> turn{};
            bool jump = false;
            for (std::size_t i = 0; i < 3; ++i) {
                turn[i] = turn_between(p0.rotation[i], p1.rotation[i]);
                jump = jump || std::abs(turn[i]) > kJumpTurn;
            }
            if (!jump) {
                for (std::size_t i = 0; i < 3; ++i)
                    blended.rotation[i] = p1.rotation[i] - static_cast<std::int32_t>(std::lround(static_cast<float>(turn[i]) * (1.0f - t)));
                changed = true;
            }
        }
        World::Anim* anim = nullptr;
        if (p0.sequence && p0.sequence == p1.sequence && p1.frame > p0.frame) {
            if (auto it = world_->anims.find(a); it != world_->anims.end() && it->second.sequence == p1.sequence &&
                                                 it->second.frame == p1.frame) {
                anim = &it->second;
                blended.frame = p0.frame + (p1.frame - p0.frame) * t;
                changed = true;
            }
        }
        if (!changed) continue;
        replaced_.push_back({a, p1});
        for (std::size_t i = 0; i < 3; ++i) {
            l.elems[i] = Value::flt(blended.location[i]);
            r.elems[i] = Value::integer(blended.rotation[i]);
        }
        if (anim) anim->frame = blended.frame;
    }
}

void GameEngine::end_blend() {
    blending_ = false;
    if (replaced_.empty()) return;
    for (const Replaced& rep : replaced_) {
        Value& l = rt_.prop(rep.actor, "Location");
        Value& r = rt_.prop(rep.actor, "Rotation");
        for (std::size_t i = 0; i < 3 && i < l.elems.size() && i < r.elems.size(); ++i) {
            l.elems[i] = Value::flt(rep.pose.location[i]);
            r.elems[i] = Value::integer(rep.pose.rotation[i]);
        }
        if (world_)
            if (auto it = world_->anims.find(rep.actor); it != world_->anims.end() && it->second.sequence == rep.pose.sequence)
                it->second.frame = rep.pose.frame;
    }
    replaced_.clear();
}

GameEngine::View GameEngine::blended_view(float t) const {
    if (t >= 1.0f || !view_.valid || !view_before_.valid) return view_;
    t = std::max(t, 0.0f);
    if (far_apart(view_before_.location, view_.location)) return view_;
    constexpr float kPi = 3.14159265358979f;
    View v = view_;
    for (std::size_t i = 0; i < 3; ++i) {
        float turn = view_.rotation[i] - view_before_.rotation[i];
        turn = std::remainder(turn, 2 * kPi);  // shortest way round
        if (std::abs(turn) > kPi / 4) return view_;  // a camera cut
        v.rotation[i] = view_.rotation[i] - turn * (1.0f - t);
        v.location[i] = view_before_.location[i] + (view_.location[i] - view_before_.location[i]) * t;
    }
    v.fov = view_before_.fov + (view_.fov - view_before_.fov) * t;
    return v;
}

GameEngine::View GameEngine::with_player_fov(View v) const {
    const float wanted = enhanced_.settings.fov;
    if (!v.valid || wanted == 90.0f || cutscene_running()) return v;
    // The game's FOV scaled as 90 degrees is to the wanted one (so a script's
    // own zoom still shows), on the horizontal at 4:3.
    constexpr float kHalfDeg = 3.14159265f / 360.0f;
    const float t = std::tan(v.fov * kHalfDeg) * std::tan(wanted * kHalfDeg);
    v.fov = std::clamp(std::atan(t) / kHalfDeg, 1.0f, 170.0f);
    return v;
}

void GameEngine::check_blend(float t, BlendCheck& out) {
    if (!world_) return;
    struct Kept {
        Object* a;
        Value location, rotation;
        float frame;
    };
    std::vector<Kept> kept;
    for (Object* a : world_->actors) {
        if (!a) continue;
        auto it = world_->anims.find(a);
        kept.push_back({a, rt_.prop(a, "Location"), rt_.prop(a, "Rotation"), it != world_->anims.end() ? it->second.frame : 0});
    }
    begin_blend(t);
    out.blended += static_cast<long>(replaced_.size());
    for (const Replaced& rep : replaced_) {
        auto before = pose_before_.find(rep.actor);
        if (before == pose_before_.end()) continue;
        const Value& l = rt_.prop(rep.actor, "Location");
        for (std::size_t i = 0; i < 3; ++i) {
            const float lo = std::min(before->second.location[i], rep.pose.location[i]) - 0.01f;
            const float hi = std::max(before->second.location[i], rep.pose.location[i]) + 0.01f;
            const float v = l.elems[i].as_float();
            if (v < lo || v > hi) {
                ++out.outside;
                break;
            }
        }
    }
    end_blend();
    const auto same = [](const Value& a, const Value& b) {
        if (a.elems.size() != b.elems.size()) return false;
        for (std::size_t i = 0; i < a.elems.size(); ++i)
            if (a.elems[i].type != b.elems[i].type || a.elems[i].i != b.elems[i].i || a.elems[i].f != b.elems[i].f) return false;
        return true;
    };
    for (const Kept& k : kept) {
        auto it = world_->anims.find(k.a);
        const float frame = it != world_->anims.end() ? it->second.frame : 0;
        if (!same(rt_.prop(k.a, "Location"), k.location) || !same(rt_.prop(k.a, "Rotation"), k.rotation) || frame != k.frame)
            ++out.not_restored;
    }
}

}  // namespace lapifors::vm
