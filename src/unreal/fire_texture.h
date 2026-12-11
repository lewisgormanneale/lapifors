#pragma once

// The Fire package's FireTexture: a texture with no stored pixels, drawn
// every frame from its sparks into an 8-bit heat field that then spreads and
// cools. Read from the original Fire.dll (UFireTexture::RedrawSparks,
// ConstantTimeTick, PostDrawSparks and the two heat-spreading loops) and
// Engine.dll (UTexture::Tick, UTexture::Prime).

#include <array>
#include <cstdint>
#include <vector>

#include "unreal/texture.h"

namespace lapifors::unreal {

class FireTexture {
public:
    // `tex` must carry fire settings; `palette` is 256 RGBA entries.
    FireTexture(const TextureInfo& tex, std::vector<std::uint8_t> palette);

    // UTexture::Tick: one ConstantTimeTick per call when MaxFrameRate is 0,
    // otherwise as many as the frame-rate limits allow for `dt` seconds.
    void tick(float dt);
    // One frame of the fire: sparks, then the heat spreads.
    void constant_time_tick();

    int width() const { return width_; }
    int height() const { return height_; }
    // The current frame as RGBA through the texture's palette.
    const std::vector<std::uint8_t>& rgba();
    // Changes every time the heat field changes.
    std::uint64_t serial() const { return serial_; }
    const std::vector<std::uint8_t>& heat() const { return heat_; }

private:
    using Spark = std::array<std::uint8_t, 8>;  // Type, Heat, X, Y, A, B, C, D
    void redraw_sparks();
    void post_draw_sparks();
    void spread_rising();
    void spread_slow();
    std::uint8_t& at(int x, int y) { return heat_[static_cast<std::size_t>(((y & vmask_) << ubits_) + (x & umask_))]; }
    Spark* new_spark();  // the next free slot, or null at SparksLimit
    void kill(Spark& s);
    void move(Spark& s);                         // MoveSpark: A, B as speeds
    void move_two(Spark& s);                     // MoveSparkTwo: A as X speed, rising 2 a frame
    void move_xy(Spark& s, std::int8_t xs, std::int8_t ys);
    void move_angle(Spark& s, std::uint8_t angle);
    void line(std::uint8_t x, std::uint8_t y, std::uint8_t dx, std::uint8_t dy, std::uint8_t h1, std::uint8_t h2);

    TextureInfo tex_;  // for its palette decode
    std::vector<std::uint8_t> palette_;
    int width_ = 0, height_ = 0, ubits_ = 0, umask_ = 0, vmask_ = 0;
    bool rising_ = false;
    std::array<std::uint8_t, 1028> table_{};  // RenderTable: the sum of four cells to the new heat
    std::vector<Spark> sparks_;               // SparksLimit slots
    int num_sparks_ = 0, sparks_limit_ = 0;
    std::uint32_t global_phase_ = 0;
    std::uint8_t aux_phase_ = 0, fx_frequency_ = 0;
    bool star_status_ = false;
    std::uint8_t prime_count_ = 0, prime_current_ = 0;
    float min_frame_rate_ = 0, max_frame_rate_ = 0, accumulator_ = 0;
    std::vector<std::uint8_t> heat_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t serial_ = 1, rgba_serial_ = 0;
};

}  // namespace lapifors::unreal
