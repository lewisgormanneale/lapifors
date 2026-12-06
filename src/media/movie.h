#pragma once

// Bink movie playback: video frames as RGBA, decoded through FFmpeg as the
// movie's clock advances, and its soundtrack as one clip.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "media/audio.h"

namespace lapifors::media {

class Movie {
public:
    ~Movie();
    Movie(const Movie&) = delete;
    Movie& operator=(const Movie&) = delete;

    // Opens a Bink file. Fails (with a reason) when this build has no FFmpeg.
    static std::unique_ptr<Movie> open(const std::filesystem::path& path, std::string& error);

    int width() const { return width_; }
    int height() const { return height_; }
    double frame_rate() const { return frame_rate_; }
    double duration() const { return duration_; }  // seconds; 0 when the file does not say

    // Moves the movie's clock forward and decodes up to the frame shown then.
    // Returns false once the movie has ended (or on a decoding error).
    bool advance(double seconds);
    double time() const { return time_; }
    bool finished() const { return finished_; }
    // Starts again from the beginning (for looping movies).
    bool rewind();

    // The frame on show: width() * height() RGBA pixels, rows top to bottom.
    const std::vector<std::uint8_t>& frame() const { return rgba_; }
    // Increases every time frame() changes.
    std::uint64_t frame_serial() const { return serial_; }

    // The soundtrack (empty if the movie has none or it cannot be decoded).
    const AudioClip& audio() const { return audio_; }

private:
    Movie();
    struct Impl;
    std::unique_ptr<Impl> impl_;
    int width_ = 0, height_ = 0;
    double frame_rate_ = 0, duration_ = 0, time_ = 0;
    bool finished_ = false;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t serial_ = 0;
    AudioClip audio_;
};

// Converts planar YUV 4:2:0 (BT.601, studio range; Bink's format) to RGBA. The
// alpha plane may be null (opaque).
void yuv420_to_rgba(const std::uint8_t* y, int y_stride, const std::uint8_t* u, int u_stride, const std::uint8_t* v,
                    int v_stride, const std::uint8_t* a, int a_stride, int width, int height, std::uint8_t* out);

}  // namespace lapifors::media
