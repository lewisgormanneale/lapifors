// Bink audio decoding through FFmpeg's Bink demuxer and decoders.

#include "media/audio.h"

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

}  // namespace lapifors::media

#else  // no FFmpeg in this build

namespace lapifors::media {

bool bink_supported() { return false; }
std::string bink_decoder_info() { return "none (built without FFmpeg)"; }

std::optional<AudioClip> decode_bink_audio(std::span<const std::uint8_t>, std::string& error) {
    error = "this build of Lapifors has no Bink decoder (FFmpeg was not built)";
    return std::nullopt;
}

}  // namespace lapifors::media

#endif
