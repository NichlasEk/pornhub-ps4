#include "hls_player.hpp"
#include "http_client.hpp"
#include "platform.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

static void plog(const std::string& msg) {
    std::ofstream f(platform::data_dir() + "/player.log", std::ios::app);
    if (f.is_open()) {
        f << msg << '\n';
    }
}

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

static std::string resolve_url(const std::string& base, const std::string& rel) {
    if (rel.rfind("http://", 0) == 0 || rel.rfind("https://", 0) == 0) {
        return rel;
    }
    if (rel.rfind("//", 0) == 0) {
        return "https:" + rel;
    }
    if (!rel.empty() && rel[0] == '/') {
        size_t proto = base.find("://");
        if (proto != std::string::npos) {
            size_t host_end = base.find('/', proto + 3);
            if (host_end != std::string::npos) {
                return base.substr(0, host_end) + rel;
            }
            return base + rel;
        }
    }
    size_t q = base.find('?');
    std::string clean = (q == std::string::npos) ? base : base.substr(0, q);
    size_t slash = clean.rfind('/');
    if (slash != std::string::npos) {
        return clean.substr(0, slash + 1) + rel;
    }
    return rel;
}

HlsPlayer::HlsPlayer() = default;

HlsPlayer::~HlsPlayer() {
    stop();
    if (video_tex_) {
        SDL_DestroyTexture(video_tex_);
        video_tex_ = nullptr;
    }
}

void HlsPlayer::set_status(const std::string& s) {
    std::lock_guard<std::mutex> lk(status_mtx_);
    status_text_ = s;
}

std::string HlsPlayer::status_text() const {
    std::lock_guard<std::mutex> lk(status_mtx_);
    return status_text_;
}

void HlsPlayer::play(const std::string& hls_url, double start_sec) {
    stop();

    stop_flag_.store(false);
    paused_.store(false);
    seek_requested_.store(false);
    seek_target_.store(start_sec);
    current_time_.store(start_sec);
    duration_.store(0.0);
    state_.store(State::Loading);
    set_status("Loading HLS playlist...");

    SDL_AudioSpec want{};
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 2048;
    SDL_AudioSpec have{};
    audio_dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (audio_dev_ != 0) {
        SDL_PauseAudioDevice(audio_dev_, 0);
    }

    worker_ = std::thread(&HlsPlayer::worker_thread, this, hls_url, start_sec);
}

void HlsPlayer::stop() {
    stop_flag_.store(true);
    if (worker_.joinable()) {
        worker_.join();
    }
    if (audio_dev_ != 0) {
        SDL_ClearQueuedAudio(audio_dev_);
        SDL_CloseAudioDevice(audio_dev_);
        audio_dev_ = 0;
    }
    state_.store(State::Idle);
    paused_.store(false);
}

void HlsPlayer::toggle_pause() {
    set_paused(!paused_.load());
}

void HlsPlayer::set_paused(bool p) {
    paused_.store(p);
    if (audio_dev_ != 0) {
        SDL_PauseAudioDevice(audio_dev_, p ? 1 : 0);
    }
    State st = state_.load();
    if (st == State::Playing && p) state_.store(State::Paused);
    else if (st == State::Paused && !p) state_.store(State::Playing);
}

void HlsPlayer::seek_relative(double delta_sec) {
    double cur = current_time_.load();
    double dur = duration_.load();
    double target = cur + delta_sec;
    if (target < 0.0) target = 0.0;
    if (dur > 0.0 && target > dur - 2.0) target = std::max(0.0, dur - 2.0);
    seek_to(target);
}

void HlsPlayer::seek_to(double target_sec) {
    if (target_sec < 0.0) target_sec = 0.0;
    seek_target_.store(target_sec);
    seek_requested_.store(true);
}

bool HlsPlayer::load_playlist(const std::string& master_url,
                              std::vector<Segment>& out_segs,
                              std::string& out_init_url,
                              double& out_dur) {
    out_segs.clear();
    out_init_url.clear();
    out_dur = 0.0;

    std::string body;
    if (!http::get_string(master_url, body, "https://www.pornhub.com/", 15, &stop_flag_)) {
        return false;
    }

    std::string media_url = master_url;
    std::string media_body = body;

    // If master playlist, pick first stream variant
    if (body.find("#EXT-X-STREAM-INF") != std::string::npos) {
        std::istringstream iss(body);
        std::string line;
        std::string chosen;
        while (std::getline(iss, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' '))
                line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            chosen = line;
            break;
        }
        if (chosen.empty()) return false;
        media_url = resolve_url(master_url, chosen);
        if (!http::get_string(media_url, media_body, "https://www.pornhub.com/", 15, &stop_flag_)) {
            return false;
        }
    }

    // Parse #EXT-X-MAP (for fMP4 .m4s HLS) + #EXTINF + segment lines
    std::istringstream iss(media_body);
    std::string line;
    double next_dur = 0.0;
    double accum = 0.0;
    while (std::getline(iss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' '))
            line.pop_back();
        if (line.empty()) continue;
        if (line.rfind("#EXT-X-MAP:", 0) == 0) {
            size_t u = line.find("URI=\"");
            if (u != std::string::npos) {
                u += 5;
                size_t ue = line.find('"', u);
                if (ue != std::string::npos) {
                    out_init_url = resolve_url(media_url, line.substr(u, ue - u));
                }
            }
        } else if (line.rfind("#EXTINF:", 0) == 0) {
            next_dur = std::atof(line.c_str() + 8);
        } else if (line[0] != '#') {
            Segment seg;
            seg.url = resolve_url(media_url, line);
            seg.start_sec = accum;
            seg.duration = (next_dur > 0.0) ? next_dur : 6.0;
            accum += seg.duration;
            out_segs.push_back(std::move(seg));
            next_dur = 0.0;
        }
    }

    out_dur = accum;
    return !out_segs.empty();
}

namespace {

struct HlsMemReader {
    const std::vector<HlsPlayer::Segment>* segs = nullptr;
    size_t cur_idx = 0;
    std::vector<uint8_t> cur_buf;
    size_t cur_pos = 0;

    // Prefetch next segment on a tiny thread
    std::thread prefetch_thread;
    std::vector<uint8_t> next_buf;
    size_t next_idx = static_cast<size_t>(-1);
    bool next_ok = false;

    std::atomic<bool>* stop_flag = nullptr;
    std::atomic<bool>* seek_flag = nullptr;
    std::atomic<bool> local_cancel{false};
    bool allow_prefetch = false;

    void start_prefetch(size_t idx) {
        if (!allow_prefetch) return;
        join_prefetch();
        if (idx >= segs->size() || stop_flag->load() || seek_flag->load()) return;
        next_idx = idx;
        next_ok = false;
        next_buf.clear();
        local_cancel.store(false);
        std::string url = (*segs)[idx].url;
        prefetch_thread = std::thread([this, url]() {
            next_ok = http::get_bytes(url, next_buf, "https://www.pornhub.com/", 30, &local_cancel);
        });
    }

    void join_prefetch() {
        if (prefetch_thread.joinable()) {
            prefetch_thread.join();
        }
    }

    void abort_prefetch() {
        local_cancel.store(true);
        join_prefetch();
    }

    ~HlsMemReader() {
        abort_prefetch();
    }

    std::string last_err;

    bool load_next_segment() {
        if (cur_idx >= segs->size()) return false;
        if (stop_flag->load() || seek_flag->load()) return false;

        if (next_idx == cur_idx) {
            join_prefetch();
            if (next_ok && !next_buf.empty()) {
                cur_buf.swap(next_buf);
                next_buf.clear();
                next_idx = static_cast<size_t>(-1);
                cur_pos = 0;
                ++cur_idx;
                start_prefetch(cur_idx);
                return true;
            }
        }

        cur_buf.clear();
        cur_pos = 0;
        std::string herr;
        if (!http::get_bytes((*segs)[cur_idx].url, cur_buf, "https://www.pornhub.com/", 30, stop_flag, &herr)) {
            last_err = "seg " + std::to_string(cur_idx) + " download failed (" + herr + ")";
            plog("load_next_segment: " + last_err);
            return false;
        }
        plog("load_next_segment: downloaded seg " + std::to_string(cur_idx) +
             " (" + std::to_string(cur_buf.size()) + " bytes)");
        ++cur_idx;
        start_prefetch(cur_idx);
        return !cur_buf.empty();
    }
};

int avio_read_cb(void* opaque, uint8_t* buf, int buf_size) {
    auto* r = static_cast<HlsMemReader*>(opaque);
    if (r->stop_flag->load() || r->seek_flag->load()) {
        return AVERROR_EOF;
    }
    while (r->cur_pos >= r->cur_buf.size()) {
        if (!r->load_next_segment()) {
            return AVERROR_EOF;
        }
    }
    size_t avail = r->cur_buf.size() - r->cur_pos;
    size_t to_copy = std::min(avail, static_cast<size_t>(buf_size));
    std::memcpy(buf, r->cur_buf.data() + r->cur_pos, to_copy);
    r->cur_pos += to_copy;
    return static_cast<int>(to_copy);
}

} // namespace

bool HlsPlayer::play_from_segment(const std::vector<Segment>& segs, size_t start_idx,
                                  const std::vector<uint8_t>& init_data, std::string& out_err) {
    if (start_idx >= segs.size()) { out_err = "invalid segment index"; return false; }

    bool is_fmp4 = !init_data.empty();
    plog("play_from_segment: start_idx=" + std::to_string(start_idx) +
         " total_segs=" + std::to_string(segs.size()) +
         " fmp4=" + std::to_string(is_fmp4 ? 1 : 0));

    HlsMemReader reader;
    reader.segs = &segs;
    reader.cur_idx = start_idx;
    reader.stop_flag = &stop_flag_;
    reader.seek_flag = &seek_requested_;
    reader.allow_prefetch = false;

    set_status("Downloading segment...");
    if (!reader.load_next_segment()) {
        out_err = reader.last_err.empty() ? "initial segment download failed" : reader.last_err;
        plog("play_from_segment: " + out_err);
        return false;
    }

    // For fMP4 HLS (#EXT-X-MAP), prepend the init-v1-a1.mp4 (ftyp+moov) header before segment 0
    if (is_fmp4) {
        std::vector<uint8_t> combined;
        combined.reserve(init_data.size() + reader.cur_buf.size());
        combined.insert(combined.end(), init_data.begin(), init_data.end());
        combined.insert(combined.end(), reader.cur_buf.begin(), reader.cur_buf.end());
        reader.cur_buf.swap(combined);
        reader.cur_pos = 0;
    }

    constexpr int kAvioBufSize = 32768;
    uint8_t* avio_buf = static_cast<uint8_t*>(av_malloc(kAvioBufSize));
    if (!avio_buf) { out_err = "av_malloc failed"; return false; }

    AVIOContext* avio_ctx = avio_alloc_context(
        avio_buf, kAvioBufSize, 0, &reader, avio_read_cb, nullptr, nullptr);
    if (!avio_ctx) {
        av_free(avio_buf);
        out_err = "avio_alloc_context failed";
        return false;
    }

    AVFormatContext* fmt_ctx = avformat_alloc_context();
    fmt_ctx->pb = avio_ctx;
    fmt_ctx->flags |= AVFMT_FLAG_CUSTOM_IO;
    fmt_ctx->probesize = 256 * 1024;
    fmt_ctx->max_analyze_duration = 1000000;

    set_status("Opening stream...");
    plog("play_from_segment: avformat_open_input");
    const AVInputFormat* in_fmt = is_fmp4 ? nullptr : av_find_input_format("mpegts");
    int r_open = avformat_open_input(&fmt_ctx, nullptr, in_fmt, nullptr);
    if (r_open < 0) {
        out_err = "avformat_open_input failed (" + std::to_string(r_open) + ")";
        plog("play_from_segment: " + out_err);
        avformat_free_context(fmt_ctx);
        av_freep(&avio_ctx->buffer);
        avio_context_free(&avio_ctx);
        return false;
    }

    set_status("Probing stream...");
    plog("play_from_segment: avformat_find_stream_info");
    int r_info = avformat_find_stream_info(fmt_ctx, nullptr);
    if (r_info < 0) {
        out_err = "avformat_find_stream_info failed (" + std::to_string(r_info) + ")";
        plog("play_from_segment: " + out_err);
        avformat_close_input(&fmt_ctx);
        av_freep(&avio_ctx->buffer);
        avio_context_free(&avio_ctx);
        return false;
    }

    int video_idx = -1;
    int audio_idx = -1;
    for (unsigned i = 0; i < fmt_ctx->nb_streams; ++i) {
        auto type = fmt_ctx->streams[i]->codecpar->codec_type;
        if (type == AVMEDIA_TYPE_VIDEO && video_idx < 0) video_idx = static_cast<int>(i);
        if (type == AVMEDIA_TYPE_AUDIO && audio_idx < 0) audio_idx = static_cast<int>(i);
    }

    plog("play_from_segment: video_idx=" + std::to_string(video_idx) +
         " audio_idx=" + std::to_string(audio_idx));

    if (video_idx < 0) {
        out_err = "no video stream found";
        avformat_close_input(&fmt_ctx);
        av_freep(&avio_ctx->buffer);
        avio_context_free(&avio_ctx);
        return false;
    }

    // Open video codec
    set_status("Opening codecs...");
    AVCodecParameters* vpar = fmt_ctx->streams[video_idx]->codecpar;
    const AVCodec* vcodec = avcodec_find_decoder(vpar->codec_id);
    if (!vcodec) {
        out_err = "video decoder not found (codec_id=" + std::to_string(vpar->codec_id) + ")";
        plog("play_from_segment: " + out_err);
        avformat_close_input(&fmt_ctx);
        av_freep(&avio_ctx->buffer);
        avio_context_free(&avio_ctx);
        return false;
    }
    AVCodecContext* vctx = avcodec_alloc_context3(vcodec);
    avcodec_parameters_to_context(vctx, vpar);
#ifdef __PS4__
    // Single-threaded H.264 avoids OpenOrbis pthread_cond deadlocks in FFmpeg
    vctx->thread_count = 1;
#else
    vctx->thread_count = 4;
#endif
    int r_vopen = avcodec_open2(vctx, vcodec, nullptr);
    if (r_vopen < 0) {
        out_err = "avcodec_open2 video failed (" + std::to_string(r_vopen) + ")";
        plog("play_from_segment: " + out_err);
        avcodec_free_context(&vctx);
        avformat_close_input(&fmt_ctx);
        av_freep(&avio_ctx->buffer);
        avio_context_free(&avio_ctx);
        return false;
    }

    // Now safe to prefetch next segment in background
    reader.allow_prefetch = true;
    reader.start_prefetch(reader.cur_idx);

    // Open audio codec (optional)
    AVCodecContext* actx = nullptr;
    SwrContext* swr = nullptr;
    if (audio_idx >= 0) {
        AVCodecParameters* apar = fmt_ctx->streams[audio_idx]->codecpar;
        const AVCodec* acodec = avcodec_find_decoder(apar->codec_id);
        if (acodec) {
            actx = avcodec_alloc_context3(acodec);
            avcodec_parameters_to_context(actx, apar);
            if (avcodec_open2(actx, acodec, nullptr) == 0) {
#if LIBAVUTIL_VERSION_MAJOR >= 58
                AVChannelLayout out_layout = AV_CHANNEL_LAYOUT_STEREO;
                swr_alloc_set_opts2(&swr,
                                    &out_layout, AV_SAMPLE_FMT_S16, 48000,
                                    &actx->ch_layout, actx->sample_fmt, actx->sample_rate,
                                    0, nullptr);
#else
                int64_t in_layout = actx->channel_layout ? static_cast<int64_t>(actx->channel_layout)
                                                         : av_get_default_channel_layout(actx->channels);
                swr = swr_alloc_set_opts(nullptr,
                                         AV_CH_LAYOUT_STEREO, AV_SAMPLE_FMT_S16, 48000,
                                         in_layout, actx->sample_fmt, actx->sample_rate,
                                         0, nullptr);
#endif
                if (swr) swr_init(swr);
            } else {
                avcodec_free_context(&actx);
            }
        }
    }

    SwsContext* sws = nullptr;
    int sws_w = 0, sws_h = 0;
    AVPixelFormat sws_fmt = AV_PIX_FMT_NONE;

    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    AVFrame* yuv_frame = av_frame_alloc();
    std::vector<uint8_t> yuv_buf;
    std::vector<uint8_t> audio_out(48000 * 2 * 2);

    AVRational v_tb = fmt_ctx->streams[video_idx]->time_base;
    double seg_base_sec = segs[start_idx].start_sec;
    bool have_first_pts = false;
    double first_pts_sec = 0.0;
    auto wall_start = std::chrono::steady_clock::now();
    double pause_accum_sec = 0.0;

    state_.store(paused_.load() ? State::Paused : State::Playing);
    set_status("");

    while (!stop_flag_.load() && !seek_requested_.load()) {
        if (paused_.load()) {
            auto p0 = std::chrono::steady_clock::now();
            while (paused_.load() && !stop_flag_.load() && !seek_requested_.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            auto p1 = std::chrono::steady_clock::now();
            pause_accum_sec += std::chrono::duration<double>(p1 - p0).count();
            if (stop_flag_.load() || seek_requested_.load()) break;
        }

        // Throttle if audio queue is well buffered (> 0.6s)
        if (audio_dev_ != 0) {
            while (SDL_GetQueuedAudioSize(audio_dev_) > 48000 * 2 * 2 * 3 / 5 &&
                   !stop_flag_.load() && !seek_requested_.load() && !paused_.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }

        int ret = av_read_frame(fmt_ctx, pkt);
        if (ret < 0) {
            break;
        }

        if (pkt->stream_index == video_idx) {
            if (avcodec_send_packet(vctx, pkt) == 0) {
                while (avcodec_receive_frame(vctx, frame) == 0) {
                    int w = frame->width;
                    int h = frame->height;
                    if (w <= 0 || h <= 0) continue;

                    if (!sws || w != sws_w || h != sws_h || frame->format != sws_fmt) {
                        if (sws) sws_freeContext(sws);
                        sws = sws_getContext(w, h, static_cast<AVPixelFormat>(frame->format),
                                             w, h, AV_PIX_FMT_YUV420P,
                                             SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
                        sws_w = w;
                        sws_h = h;
                        sws_fmt = static_cast<AVPixelFormat>(frame->format);
                        int needed = av_image_get_buffer_size(AV_PIX_FMT_YUV420P, w, h, 1);
                        yuv_buf.resize(static_cast<size_t>(needed));
                        av_image_fill_arrays(yuv_frame->data, yuv_frame->linesize,
                                             yuv_buf.data(), AV_PIX_FMT_YUV420P, w, h, 1);
                    }

                    sws_scale(sws, frame->data, frame->linesize, 0, h,
                              yuv_frame->data, yuv_frame->linesize);

                    // Compute PTS and pace video
                    int64_t pts = frame->best_effort_timestamp;
                    if (pts != AV_NOPTS_VALUE) {
                        double pts_sec = pts * av_q2d(v_tb);
                        if (!have_first_pts) {
                            have_first_pts = true;
                            first_pts_sec = pts_sec;
                            wall_start = std::chrono::steady_clock::now();
                            pause_accum_sec = 0.0;
                        }
                        double rel = pts_sec - first_pts_sec;
                        current_time_.store(seg_base_sec + rel);

                        double elapsed = std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - wall_start).count() - pause_accum_sec;
                        double diff = rel - elapsed;
                        if (diff > 0.005 && diff < 1.0) {
                            std::this_thread::sleep_for(
                                std::chrono::milliseconds(static_cast<int>(diff * 1000.0)));
                        }
                    }

                    // Publish YUV420P frame
                    {
                        std::lock_guard<std::mutex> lk(frame_mtx_);
                        latest_frame_.width = w;
                        latest_frame_.height = h;
                        size_t y_sz = static_cast<size_t>(w) * static_cast<size_t>(h);
                        size_t uv_sz = static_cast<size_t>(w / 2) * static_cast<size_t>(h / 2);
                        latest_frame_.y.resize(y_sz);
                        latest_frame_.u.resize(uv_sz);
                        latest_frame_.v.resize(uv_sz);
                        for (int r = 0; r < h; ++r) {
                            std::memcpy(latest_frame_.y.data() + r * w,
                                        yuv_frame->data[0] + r * yuv_frame->linesize[0], w);
                        }
                        for (int r = 0; r < h / 2; ++r) {
                            std::memcpy(latest_frame_.u.data() + r * (w / 2),
                                        yuv_frame->data[1] + r * yuv_frame->linesize[1], w / 2);
                            std::memcpy(latest_frame_.v.data() + r * (w / 2),
                                        yuv_frame->data[2] + r * yuv_frame->linesize[2], w / 2);
                        }
                        ++latest_frame_.serial;
                    }
                }
            }
        } else if (pkt->stream_index == audio_idx && actx && swr && audio_dev_ != 0) {
            if (avcodec_send_packet(actx, pkt) == 0) {
                while (avcodec_receive_frame(actx, frame) == 0) {
                    int out_samples = static_cast<int>(av_rescale_rnd(
                        swr_get_delay(swr, actx->sample_rate) + frame->nb_samples,
                        48000, actx->sample_rate, AV_ROUND_UP));
                    size_t needed_bytes = static_cast<size_t>(out_samples) * 2 * 2;
                    if (audio_out.size() < needed_bytes) audio_out.resize(needed_bytes);
                    uint8_t* out_ptr = audio_out.data();
                    int converted = swr_convert(swr, &out_ptr, out_samples,
                                                const_cast<const uint8_t**>(frame->extended_data),
                                                frame->nb_samples);
                    if (converted > 0) {
                        SDL_QueueAudio(audio_dev_, audio_out.data(),
                                       static_cast<Uint32>(converted * 2 * 2));
                    }
                }
            }
        }

        av_packet_unref(pkt);
    }

    reader.abort_prefetch();

    av_frame_free(&yuv_frame);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    if (sws) sws_freeContext(sws);
    if (swr) swr_free(&swr);
    if (actx) avcodec_free_context(&actx);
    avcodec_free_context(&vctx);
    avformat_close_input(&fmt_ctx);
    if (avio_ctx) {
        av_freep(&avio_ctx->buffer);
        avio_context_free(&avio_ctx);
    }

    return true;
}

void HlsPlayer::worker_thread(std::string hls_url, double start_sec) {
    plog("=== play: " + hls_url);
    std::vector<Segment> segs;
    std::string init_url;
    double total_dur = 0.0;
    if (!load_playlist(hls_url, segs, init_url, total_dur)) {
        plog("load_playlist failed");
        if (!stop_flag_.load()) {
            state_.store(State::Error);
            set_status("Failed to load HLS stream");
        }
        return;
    }
    plog("load_playlist ok: " + std::to_string(segs.size()) + " segs, dur=" +
         std::to_string(total_dur) + (init_url.empty() ? " (mpegts)" : " (fmp4)"));

    std::vector<uint8_t> init_data;
    if (!init_url.empty()) {
        set_status("Downloading fMP4 init...");
        std::string ierr;
        if (!http::get_bytes(init_url, init_data, "https://www.pornhub.com/", 20, &stop_flag_, &ierr)) {
            plog("init segment download failed: " + ierr);
            if (!stop_flag_.load()) {
                state_.store(State::Error);
                set_status("Error: init segment failed (" + ierr + ")");
            }
            return;
        }
        plog("init segment ok: " + std::to_string(init_data.size()) + " bytes");
    }

    duration_.store(total_dur);
    double target = start_sec;

    while (!stop_flag_.load()) {
        // Find segment containing `target`
        size_t seg_idx = 0;
        for (size_t i = 0; i < segs.size(); ++i) {
            if (target >= segs[i].start_sec && target < segs[i].start_sec + segs[i].duration) {
                seg_idx = i;
                break;
            }
            if (target >= segs[i].start_sec) seg_idx = i;
        }

        seek_requested_.store(false);
        if (audio_dev_ != 0) SDL_ClearQueuedAudio(audio_dev_);
        current_time_.store(segs[seg_idx].start_sec);
        state_.store(State::Loading);
        set_status("Buffering...");

        std::string play_err;
        if (!play_from_segment(segs, seg_idx, init_data, play_err)) {
            if (!stop_flag_.load() && !seek_requested_.load()) {
                state_.store(State::Error);
                set_status(play_err.empty() ? "Playback error" : ("Error: " + play_err));
            }
            break;
        }

        if (seek_requested_.load()) {
            target = seek_target_.load();
            continue;
        }

        if (!stop_flag_.load()) {
            state_.store(State::Ended);
            set_status("Playback finished");
        }
        break;
    }
}

void HlsPlayer::render(SDL_Renderer* renderer, int win_w, int win_h) {
    {
        std::lock_guard<std::mutex> lk(frame_mtx_);
        if (latest_frame_.serial != uploaded_serial_ &&
            latest_frame_.width > 0 && latest_frame_.height > 0) {
            if (!video_tex_ || tex_w_ != latest_frame_.width || tex_h_ != latest_frame_.height) {
                if (video_tex_) SDL_DestroyTexture(video_tex_);
                video_tex_ = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_IYUV,
                                               SDL_TEXTUREACCESS_STREAMING,
                                               latest_frame_.width, latest_frame_.height);
                tex_w_ = latest_frame_.width;
                tex_h_ = latest_frame_.height;
            }
            if (video_tex_) {
                SDL_UpdateYUVTexture(video_tex_, nullptr,
                                     latest_frame_.y.data(), tex_w_,
                                     latest_frame_.u.data(), tex_w_ / 2,
                                     latest_frame_.v.data(), tex_w_ / 2);
            }
            uploaded_serial_ = latest_frame_.serial;
        }
    }

    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);

    if (video_tex_ && tex_w_ > 0 && tex_h_ > 0) {
        double video_ar = static_cast<double>(tex_w_) / static_cast<double>(tex_h_);
        double win_ar = static_cast<double>(win_w) / static_cast<double>(win_h);
        SDL_Rect dst{};
        if (video_ar > win_ar) {
            dst.w = win_w;
            dst.h = static_cast<int>(win_w / video_ar);
            dst.x = 0;
            dst.y = (win_h - dst.h) / 2;
        } else {
            dst.h = win_h;
            dst.w = static_cast<int>(win_h * video_ar);
            dst.x = (win_w - dst.w) / 2;
            dst.y = 0;
        }
        SDL_RenderCopy(renderer, video_tex_, nullptr, &dst);
    }
}
