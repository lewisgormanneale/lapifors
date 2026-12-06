// lapifors movie: inspect a Bink movie and save its frames or soundtrack.

#include "app/commands.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "media/audio.h"
#include "media/movie.h"
#include "platform/paths.h"
#include "platform/png.h"

namespace lapifors {

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors movie <file.bik> [--png FILE] [--at SECONDS] [--wav FILE]\n"
                 "\n"
                 "Plays a Bink movie through to the end and reports its size, frame rate,\n"
                 "length and soundtrack. --png saves the frame on show at --at seconds\n"
                 "(default: the first); --wav saves the soundtrack.\n");
    return 2;
}

}  // namespace

int run_movie(std::span<char*> args) {
    if (args.empty()) return usage();
    std::string png, wav;
    double at = 0;
    for (std::size_t i = 1; i + 1 < args.size(); i += 2) {
        const std::string_view opt = args[i];
        if (opt == "--png") png = args[i + 1];
        else if (opt == "--wav") wav = args[i + 1];
        else if (opt == "--at") at = std::atof(args[i + 1]);
        else return usage();
    }
    if (args.size() % 2 == 0) return usage();
    std::string error;
    auto movie = media::Movie::open(path_from_utf8(args[0]), error);
    if (!movie) {
        std::fprintf(stderr, "lapifors movie: %s\n", error.c_str());
        return 1;
    }
    std::printf("size:      %dx%d\n", movie->width(), movie->height());
    std::printf("rate:      %.3f frames a second\n", movie->frame_rate());
    const auto& audio = movie->audio();
    if (audio.channels)
        std::printf("sound:     %d Hz, %d channel(s), %.2f seconds\n", audio.sample_rate, audio.channels, audio.seconds());
    else
        std::printf("sound:     none\n");
    // Play it through at its own frame rate, counting the frames shown.
    const double step = 1.0 / movie->frame_rate();
    std::uint64_t last = movie->frame_serial(), frames = last ? 1 : 0;
    bool saved = false;
    auto save = [&]() -> bool {
        if (png.empty() || saved) return true;
        saved = true;
        if (!write_png(path_from_utf8(png), movie->frame(), movie->width(), movie->height())) {
            std::fprintf(stderr, "lapifors movie: cannot write %s\n", png.c_str());
            return false;
        }
        return true;
    };
    if (at <= 0 && !save()) return 1;
    while (movie->advance(step)) {
        if (movie->frame_serial() != last) {
            last = movie->frame_serial();
            ++frames;
        }
        if (movie->time() >= at && !save()) return 1;
        if (movie->time() > 3600) break;
    }
    if (!save()) return 1;
    std::printf("frames:    %llu, %.2f seconds\n", static_cast<unsigned long long>(frames), movie->time());
    if (!wav.empty() && audio.channels && !media::write_wav(path_from_utf8(wav), audio)) {
        std::fprintf(stderr, "lapifors movie: cannot write %s\n", wav.c_str());
        return 1;
    }
    return 0;
}

}  // namespace lapifors
