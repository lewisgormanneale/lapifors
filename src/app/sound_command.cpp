// `lapifors sound`: list, check and export the sounds in .uax packages.

#include "app/commands.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "media/audio.h"
#include "platform/paths.h"
#include "platform/text.h"
#include "unreal/package.h"
#include "unreal/sound.h"

namespace lapifors {

namespace {

namespace fs = std::filesystem;
using namespace unreal;

int usage() {
    std::fprintf(stderr,
                 "usage: lapifors sound <package> [--wav DIR] [--name NAME]\n"
                 "       lapifors sound --scan <folder>\n"
                 "\n"
                 "Lists the sounds in a package. --wav decodes each one (or just NAME) and writes it\n"
                 "as a 16-bit .wav file. --scan decodes every sound under a folder and reports any\n"
                 "that fail.\n");
    return 1;
}

std::vector<ObjectRef> sound_refs(const Package& pkg) {
    std::vector<ObjectRef> refs;
    for (std::size_t i = 0; i < pkg.exports().size(); ++i) {
        if (pkg.export_class(pkg.exports()[i]) == "Sound") refs.push_back(static_cast<ObjectRef>(i + 1));
    }
    return refs;
}

std::optional<media::AudioClip> decode(const Sound& s, std::string& error) {
    if (s.file_type == "wav") return media::decode_wav(s.data, error);
    if (s.file_type == "bik") return media::decode_bink_audio(s.data, error);
    error = "unknown sound file type '" + s.file_type + "'";
    return std::nullopt;
}

std::string file_name_for(std::string_view object_path) {
    std::string out;
    for (char c : object_path) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '-' || c == '_';
        out += ok ? c : '_';
    }
    return out + ".wav";
}

int scan(const fs::path& dir) {
    std::error_code ec;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (ec) break;
        if (it->is_regular_file() && to_lower(path_to_utf8(it->path().extension())) == ".uax")
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    std::size_t total = 0, failed = 0, silent = 0;
    double seconds = 0;
    std::map<std::string, std::size_t> types;
    std::map<std::string, std::size_t> formats;
    for (const auto& f : files) {
        std::string error;
        auto pkg = Package::open(f, error);
        std::string rel = path_to_utf8(fs::relative(f, dir, ec));
        if (!pkg) {
            std::printf("FAIL  %s: %s\n", rel.c_str(), error.c_str());
            ++failed;
            continue;
        }
        for (ObjectRef ref : sound_refs(*pkg)) {
            ++total;
            auto sound = read_sound(*pkg, ref, error);
            std::optional<media::AudioClip> clip;
            if (sound) {
                ++types[sound->file_type];
                clip = decode(*sound, error);
            }
            if (!clip) {
                if (failed++ < 10) std::printf("FAIL  %s: %s: %s\n", rel.c_str(), pkg->object_path(ref).c_str(), error.c_str());
                continue;
            }
            seconds += clip->seconds();
            if (clip->samples.empty()) ++silent;
            ++formats[std::to_string(clip->sample_rate) + " Hz " + (clip->channels == 1 ? "mono" : "stereo")];
        }
    }
    std::printf("sounds:    %zu decoded, %zu failed (%zu files)\n", total - failed, failed, files.size());
    for (const auto& [t, n] : types) std::printf("type:      %-5s %zu\n", t.c_str(), n);
    for (const auto& [fmt, n] : formats) std::printf("format:    %-18s %zu\n", fmt.c_str(), n);
    std::printf("length:    %.1f minutes in total, %zu empty\n", seconds / 60.0, silent);
    std::printf("decoder:   %s\n", media::bink_decoder_info().c_str());
    return failed == 0 ? 0 : 1;
}

}  // namespace

int run_sound(std::span<char*> args) {
    std::string file, only;
    fs::path out_dir;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view a = args[i];
        if (a == "--scan") {
            if (i + 1 >= args.size()) return usage();
            return scan(path_from_utf8(args[i + 1]));
        } else if (a == "--wav" && i + 1 < args.size()) {
            out_dir = path_from_utf8(args[++i]);
        } else if (a == "--name" && i + 1 < args.size()) {
            only = args[++i];
        } else if (!a.empty() && a[0] != '-' && file.empty()) {
            file = a;
        } else {
            return usage();
        }
    }
    if (file.empty()) return usage();

    std::string error;
    auto pkg = Package::open(path_from_utf8(file), error);
    if (!pkg) {
        std::fprintf(stderr, "lapifors sound: %s: %s\n", file.c_str(), error.c_str());
        return 1;
    }
    if (!out_dir.empty()) {
        if (is_inside_lapifors_repo(out_dir)) {
            std::fprintf(stderr,
                         "lapifors sound: refusing to write game sounds inside the Lapifors source "
                         "folder; choose a --wav folder outside the repository\n");
            return 1;
        }
        std::error_code ec;
        fs::create_directories(out_dir, ec);
    }

    int failures = 0, matched = 0;
    for (ObjectRef ref : sound_refs(*pkg)) {
        std::string name = pkg->object_path(ref);
        if (!only.empty() && !iequals(name, only) && !iequals(pkg->object_name(ref), only)) continue;
        ++matched;
        auto sound = read_sound(*pkg, ref, error);
        if (!sound) {
            std::printf("%-52s error: %s\n", name.c_str(), error.c_str());
            ++failures;
            continue;
        }
        if (out_dir.empty()) {
            std::printf("%-52s %-3s %8zu bytes\n", name.c_str(), sound->file_type.c_str(), sound->data.size());
            continue;
        }
        auto clip = decode(*sound, error);
        if (!clip) {
            std::printf("%-52s error: %s\n", name.c_str(), error.c_str());
            ++failures;
            continue;
        }
        fs::path path = out_dir / path_from_utf8(file_name_for(name));
        if (!media::write_wav(path, *clip)) {
            std::printf("%-52s error: cannot write %s\n", name.c_str(), path_to_utf8(path).c_str());
            ++failures;
            continue;
        }
        std::printf("%-52s %-3s %6d Hz %s %6.2f s\n", name.c_str(), sound->file_type.c_str(), clip->sample_rate,
                    clip->channels == 1 ? "mono  " : "stereo", clip->seconds());
    }
    if (!only.empty() && matched == 0) {
        std::fprintf(stderr, "lapifors sound: no sound named '%s'\n", only.c_str());
        return 1;
    }
    return failures == 0 ? 0 : 1;
}

}  // namespace lapifors
