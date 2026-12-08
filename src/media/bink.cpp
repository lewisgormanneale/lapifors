// Bink audio and movie decoding through FFmpeg's Bink demuxer and decoders.

#include "media/audio.h"
#include "media/movie.h"

#include <algorithm>
#include <fstream>
#include <iterator>

namespace lapifors::media {

void yuv420_to_rgba(const std::uint8_t* y, int y_stride, const std::uint8_t* u, int u_stride, const std::uint8_t* v,
                    int v_stride, const std::uint8_t* a, int a_stride, int width, int height, std::uint8_t* out) {
    // BT.601, studio range, in 16.16 fixed point.
    for (int row = 0; row < height; ++row) {
        const std::uint8_t* yr = y + static_cast<std::ptrdiff_t>(row) * y_stride;
        const std::uint8_t* ur = u + static_cast<std::ptrdiff_t>(row / 2) * u_stride;
        const std::uint8_t* vr = v + static_cast<std::ptrdiff_t>(row / 2) * v_stride;
        const std::uint8_t* ar = a ? a + static_cast<std::ptrdiff_t>(row) * a_stride : nullptr;
        std::uint8_t* o = out + static_cast<std::size_t>(row) * static_cast<std::size_t>(width) * 4;
        for (int x = 0; x < width; ++x) {
            const int c = (yr[x] - 16) * 76309;
            const int d = ur[x / 2] - 128, e = vr[x / 2] - 128;
            o[0] = static_cast<std::uint8_t>(std::clamp((c + 104597 * e + 32768) >> 16, 0, 255));
            o[1] = static_cast<std::uint8_t>(std::clamp((c - 25675 * d - 53279 * e + 32768) >> 16, 0, 255));
            o[2] = static_cast<std::uint8_t>(std::clamp((c + 132201 * d + 32768) >> 16, 0, 255));
            o[3] = ar ? ar[x] : 255;
            o += 4;
        }
    }
}

namespace {
[[maybe_unused]] std::optional<std::vector<std::uint8_t>> read_file(const std::filesystem::path& path, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open " + path.string();
        return std::nullopt;
    }
    std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return data;
}
}  // namespace

}  // namespace lapifors::media

#ifdef LAPIFORS_HAVE_FFMPEG

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/log.h>
}

namespace lapifors::media {

namespace {

// FFmpeg reads the file through these callbacks, straight from memory.
struct MemoryReader {
    std::span<const std::uint8_t> data;
    std::int64_t pos = 0;

    static int read(void* opaque, std::uint8_t* buf, int size) {
        auto* r = static_cast<MemoryReader*>(opaque);
        auto left = static_cast<std::int64_t>(r->data.size()) - r->pos;
        if (left <= 0) return AVERROR_EOF;
        int n = static_cast<int>(std::min<std::int64_t>(size, left));
        std::memcpy(buf, r->data.data() + r->pos, static_cast<std::size_t>(n));
        r->pos += n;
        return n;
    }

    static std::int64_t seek(void* opaque, std::int64_t offset, int whence) {
        auto* r = static_cast<MemoryReader*>(opaque);
        const auto size = static_cast<std::int64_t>(r->data.size());
        switch (whence & ~AVSEEK_FORCE) {
            case AVSEEK_SIZE: return size;
            case SEEK_SET: break;
            case SEEK_CUR: offset += r->pos; break;
            case SEEK_END: offset += size; break;
            default: return -1;
        }
        if (offset < 0 || offset > size) return -1;
        r->pos = offset;
        return offset;
    }
};

struct AvioDeleter {
    void operator()(AVIOContext* c) const {
        av_freep(&c->buffer);
        avio_context_free(&c);
    }
};
struct FormatDeleter {
    void operator()(AVFormatContext* c) const { avformat_close_input(&c); }
};
struct CodecDeleter {
    void operator()(AVCodecContext* c) const { avcodec_free_context(&c); }
};
struct PacketDeleter {
    void operator()(AVPacket* p) const { av_packet_free(&p); }
};
struct FrameDeleter {
    void operator()(AVFrame* f) const { av_frame_free(&f); }
};

std::string av_error(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, buf, sizeof buf);
    return buf;
}

std::int16_t to_s16(float f) {
    if (!(f == f)) return 0;  // NaN
    f = std::clamp(f, -1.0f, 1.0f);
    return static_cast<std::int16_t>(std::lrint(f * 32767.0f));
}

// Appends a decoded frame to the clip as interleaved 16-bit samples.
bool append_frame(const AVFrame* frame, int channels, AudioClip& clip, std::string& error) {
    const auto fmt = static_cast<AVSampleFormat>(frame->format);
    const bool planar = av_sample_fmt_is_planar(fmt);
    const int n = frame->nb_samples;
    const std::size_t base = clip.samples.size();
    clip.samples.resize(base + static_cast<std::size_t>(n) * static_cast<std::size_t>(channels));
    std::int16_t* out = clip.samples.data() + base;
    for (int c = 0; c < channels; ++c) {
        for (int i = 0; i < n; ++i) {
            const int idx = planar ? i : i * channels + c;
            const std::uint8_t* plane = frame->extended_data[planar ? c : 0];
            std::int16_t s;
            switch (av_get_packed_sample_fmt(fmt)) {
                case AV_SAMPLE_FMT_FLT: {
                    float f;
                    std::memcpy(&f, plane + 4 * idx, 4);
                    s = to_s16(f);
                    break;
                }
                case AV_SAMPLE_FMT_S16:
                    std::memcpy(&s, plane + 2 * idx, 2);
                    break;
                default:
                    const char* name = av_get_sample_fmt_name(fmt);
                    error = std::string("unexpected sample format ") + (name ? name : "?");
                    return false;
            }
            out[static_cast<std::size_t>(i) * channels + c] = s;
        }
    }
    return true;
}

}  // namespace

bool bink_supported() { return true; }

std::string bink_decoder_info() {
    return std::string("FFmpeg ") + av_version_info() + " (libavcodec " + AV_STRINGIFY(LIBAVCODEC_VERSION) + ")";
}

std::optional<AudioClip> decode_bink_audio(std::span<const std::uint8_t> file, std::string& error) {
    av_log_set_level(AV_LOG_ERROR);
    MemoryReader reader{file};
    constexpr int kBufferSize = 32 * 1024;
    auto* buffer = static_cast<std::uint8_t*>(av_malloc(kBufferSize));
    if (!buffer) {
        error = "out of memory";
        return std::nullopt;
    }
    std::unique_ptr<AVIOContext, AvioDeleter> io(
        avio_alloc_context(buffer, kBufferSize, 0, &reader, &MemoryReader::read, nullptr, &MemoryReader::seek));
    if (!io) {
        av_free(buffer);
        error = "out of memory";
        return std::nullopt;
    }

    AVFormatContext* raw = avformat_alloc_context();
    if (!raw) {
        error = "out of memory";
        return std::nullopt;
    }
    raw->pb = io.get();
    raw->flags |= AVFMT_FLAG_CUSTOM_IO;
    const AVInputFormat* bink = av_find_input_format("bink");
    if (int r = avformat_open_input(&raw, nullptr, bink, nullptr); r < 0) {
        error = "not a Bink file (" + av_error(r) + ")";
        return std::nullopt;  // avformat_open_input frees the context on failure
    }
    std::unique_ptr<AVFormatContext, FormatDeleter> fmt(raw);
    if (int r = avformat_find_stream_info(fmt.get(), nullptr); r < 0) {
        error = "cannot read Bink stream info (" + av_error(r) + ")";
        return std::nullopt;
    }

    int stream = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (stream < 0) {
        error = "Bink file has no audio track";
        return std::nullopt;
    }
    const AVCodecParameters* par = fmt->streams[stream]->codecpar;
    const AVCodec* codec = avcodec_find_decoder(par->codec_id);
    if (!codec) {
        error = "no decoder for this Bink audio track";
        return std::nullopt;
    }
    std::unique_ptr<AVCodecContext, CodecDeleter> dec(avcodec_alloc_context3(codec));
    if (!dec || avcodec_parameters_to_context(dec.get(), par) < 0) {
        error = "cannot set up the Bink audio decoder";
        return std::nullopt;
    }
    if (int r = avcodec_open2(dec.get(), codec, nullptr); r < 0) {
        error = "cannot open the Bink audio decoder (" + av_error(r) + ")";
        return std::nullopt;
    }

    AudioClip clip;
    clip.sample_rate = dec->sample_rate;
    clip.channels = dec->ch_layout.nb_channels;
    if (clip.sample_rate <= 0 || clip.channels <= 0 || clip.channels > 8) {
        error = "Bink audio track has a bad format";
        return std::nullopt;
    }

    std::unique_ptr<AVPacket, PacketDeleter> pkt(av_packet_alloc());
    std::unique_ptr<AVFrame, FrameDeleter> frame(av_frame_alloc());
    auto drain = [&]() -> bool {
        for (;;) {
            int r = avcodec_receive_frame(dec.get(), frame.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) {
                error = "Bink audio decoding failed (" + av_error(r) + ")";
                return false;
            }
            bool ok = append_frame(frame.get(), clip.channels, clip, error);
            av_frame_unref(frame.get());
            if (!ok) return false;
        }
    };
    for (;;) {
        int r = av_read_frame(fmt.get(), pkt.get());
        if (r == AVERROR_EOF) break;
        if (r < 0) {
            error = "cannot read Bink data (" + av_error(r) + ")";
            return std::nullopt;
        }
        if (pkt->stream_index == stream) {
            r = avcodec_send_packet(dec.get(), pkt.get());
            av_packet_unref(pkt.get());
            if (r < 0 && r != AVERROR(EAGAIN)) {
                error = "Bink audio decoding failed (" + av_error(r) + ")";
                return std::nullopt;
            }
            if (!drain()) return std::nullopt;
        } else {
            av_packet_unref(pkt.get());
        }
    }
    avcodec_send_packet(dec.get(), nullptr);
    if (!drain()) return std::nullopt;
    return clip;
}

// ---- movies ----

struct Movie::Impl {
    std::vector<std::uint8_t> file;
    MemoryReader reader;
    std::unique_ptr<AVIOContext, AvioDeleter> io;
    std::unique_ptr<AVFormatContext, FormatDeleter> fmt;
    std::unique_ptr<AVCodecContext, CodecDeleter> dec;
    std::unique_ptr<AVPacket, PacketDeleter> pkt{av_packet_alloc()};
    std::unique_ptr<AVFrame, FrameDeleter> frame{av_frame_alloc()};
    int stream = -1;
    double time_base = 0;
    double next_pts = 0;  // when the next decoded frame is due
    bool input_done = false;
    std::vector<std::uint8_t> neutral;  // one row of neutral colour, for brightness-only movies
};

Movie::Movie() : impl_(std::make_unique<Impl>()) {}
Movie::~Movie() = default;

std::unique_ptr<Movie> Movie::open(const std::filesystem::path& path, std::string& error) {
    av_log_set_level(AV_LOG_ERROR);
    auto data = read_file(path, error);
    if (!data) return nullptr;
    std::unique_ptr<Movie> m(new Movie());
    Impl& im = *m->impl_;
    im.file = std::move(*data);
    im.reader = MemoryReader{im.file};
    constexpr int kBufferSize = 64 * 1024;
    auto* buffer = static_cast<std::uint8_t*>(av_malloc(kBufferSize));
    if (!buffer) {
        error = "out of memory";
        return nullptr;
    }
    im.io.reset(avio_alloc_context(buffer, kBufferSize, 0, &im.reader, &MemoryReader::read, nullptr, &MemoryReader::seek));
    if (!im.io) {
        av_free(buffer);
        error = "out of memory";
        return nullptr;
    }
    AVFormatContext* raw = avformat_alloc_context();
    if (!raw) {
        error = "out of memory";
        return nullptr;
    }
    raw->pb = im.io.get();
    raw->flags |= AVFMT_FLAG_CUSTOM_IO;
    if (int r = avformat_open_input(&raw, nullptr, av_find_input_format("bink"), nullptr); r < 0) {
        error = "not a Bink file (" + av_error(r) + ")";
        return nullptr;
    }
    im.fmt.reset(raw);
    if (int r = avformat_find_stream_info(im.fmt.get(), nullptr); r < 0) {
        error = "cannot read Bink stream info (" + av_error(r) + ")";
        return nullptr;
    }
    im.stream = av_find_best_stream(im.fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (im.stream < 0) {
        error = "Bink file has no video track";
        return nullptr;
    }
    AVStream* st = im.fmt->streams[im.stream];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) {
        error = "no decoder for this Bink video track";
        return nullptr;
    }
    im.dec.reset(avcodec_alloc_context3(codec));
    if (!im.dec || avcodec_parameters_to_context(im.dec.get(), st->codecpar) < 0) {
        error = "cannot set up the Bink video decoder";
        return nullptr;
    }
    if (int r = avcodec_open2(im.dec.get(), codec, nullptr); r < 0) {
        error = "cannot open the Bink video decoder (" + av_error(r) + ")";
        return nullptr;
    }
    m->width_ = im.dec->width;
    m->height_ = im.dec->height;
    if (m->width_ <= 0 || m->height_ <= 0 || m->width_ > 8192 || m->height_ > 8192) {
        error = "Bink video has a bad size";
        return nullptr;
    }
    im.time_base = av_q2d(st->time_base);
    const AVRational rate = st->avg_frame_rate.num ? st->avg_frame_rate : st->r_frame_rate;
    m->frame_rate_ = rate.num && rate.den ? av_q2d(rate) : 15.0;
    if (st->duration > 0 && im.time_base > 0) m->duration_ = static_cast<double>(st->duration) * im.time_base;
    m->rgba_.assign(static_cast<std::size_t>(m->width_) * static_cast<std::size_t>(m->height_) * 4, 0);
    for (std::size_t i = 3; i < m->rgba_.size(); i += 4) m->rgba_[i] = 255;
    // The soundtrack, decoded whole (it is small next to the video).
    std::string audio_error;
    if (auto clip = decode_bink_audio(im.file, audio_error)) m->audio_ = std::move(*clip);
    // Show the first frame straight away.
    m->advance(0);
    return m;
}

bool Movie::advance(double seconds) {
    if (finished_) return false;
    Impl& im = *impl_;
    time_ += std::max(0.0, seconds);
    // Decode every frame that is due by now; show the last of them.
    for (;;) {
        if (im.next_pts > time_ + 1e-6 && serial_ > 0) return true;
        int r = avcodec_receive_frame(im.dec.get(), im.frame.get());
        if (r == 0) {
            const AVFrame* f = im.frame.get();
            const double pts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp * im.time_base
                                                                           : im.next_pts;
            const bool alpha = f->format == AV_PIX_FMT_YUVA420P;
            if ((f->format == AV_PIX_FMT_YUV420P || alpha) && f->width == width_ && f->height == height_) {
                // Some of the game's movies carry only brightness: both colour
                // planes are all zero (the newspaper's moving photo). They are
                // shown in grey, as neutral colour, not as the green that
                // zero colour would decode to.
                const int cw = (width_ + 1) / 2, ch = (height_ + 1) / 2;
                bool grey = true;
                for (int row = 0; row < ch && grey; ++row)
                    for (int p = 1; p <= 2 && grey; ++p) {
                        const std::uint8_t* r = f->data[p] + static_cast<std::ptrdiff_t>(row) * f->linesize[p];
                        grey = std::all_of(r, r + cw, [](std::uint8_t b) { return b == 0; });
                    }
                if (grey) im.neutral.assign(static_cast<std::size_t>(cw), 128);
                const std::uint8_t* u = grey ? im.neutral.data() : f->data[1];
                const std::uint8_t* v = grey ? im.neutral.data() : f->data[2];
                yuv420_to_rgba(f->data[0], f->linesize[0], u, grey ? 0 : f->linesize[1], v, grey ? 0 : f->linesize[2],
                               alpha ? f->data[3] : nullptr, alpha ? f->linesize[3] : 0, width_, height_, rgba_.data());
                ++serial_;
            }
            im.next_pts = pts + 1.0 / frame_rate_;
            av_frame_unref(im.frame.get());
            continue;
        }
        if (r == AVERROR_EOF) {
            finished_ = time_ >= im.next_pts - 1e-6 || serial_ == 0;
            if (finished_) return false;
            return true;  // the last frame stays up for its full time
        }
        if (r != AVERROR(EAGAIN)) {
            finished_ = true;
            return false;
        }
        // The decoder wants more input.
        if (im.input_done) {
            avcodec_send_packet(im.dec.get(), nullptr);
            continue;
        }
        r = av_read_frame(im.fmt.get(), im.pkt.get());
        if (r < 0) {
            im.input_done = true;
            avcodec_send_packet(im.dec.get(), nullptr);
            continue;
        }
        if (im.pkt->stream_index == im.stream) avcodec_send_packet(im.dec.get(), im.pkt.get());
        av_packet_unref(im.pkt.get());
    }
}

bool Movie::rewind() {
    Impl& im = *impl_;
    if (av_seek_frame(im.fmt.get(), im.stream, 0, AVSEEK_FLAG_BACKWARD) < 0) return false;
    avcodec_flush_buffers(im.dec.get());
    im.input_done = false;
    im.next_pts = 0;
    time_ = 0;
    finished_ = false;
    serial_ = 0;
    return advance(0);
}

}  // namespace lapifors::media

#else  // no FFmpeg in this build

namespace lapifors::media {

bool bink_supported() { return false; }
std::string bink_decoder_info() { return "none (built without FFmpeg)"; }

std::optional<AudioClip> decode_bink_audio(std::span<const std::uint8_t>, std::string& error) {
    error = "this build of Lapifors has no Bink decoder (FFmpeg was not built)";
    return std::nullopt;
}

struct Movie::Impl {};
Movie::Movie() = default;
Movie::~Movie() = default;
std::unique_ptr<Movie> Movie::open(const std::filesystem::path&, std::string& error) {
    error = "this build of Lapifors has no Bink decoder (FFmpeg was not built)";
    return nullptr;
}
bool Movie::advance(double) { return false; }
bool Movie::rewind() { return false; }

}  // namespace lapifors::media

#endif
