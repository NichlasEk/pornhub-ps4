#include "hls_player.hpp"
#include "http_client.hpp"
#include "platform.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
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
    double base = scrub_active_.load() ? scrub_target_.load() : current_time_.load();
    double dur = duration_.load();
    double target = base + delta_sec;
    if (target < 0.0) target = 0.0;
    if (dur > 0.0 && target > dur - 2.0) target = std::max(0.0, dur - 2.0);
    scrub_target_.store(target);
    scrub_active_.store(true);
    scrub_commit_at_ms_ = SDL_GetTicks() + 250;
}

void HlsPlayer::seek_to(double target_sec) {
    if (target_sec < 0.0) target_sec = 0.0;
    scrub_active_.store(false);
    seek_target_.store(target_sec);
    current_time_.store(target_sec);
    seek_requested_.store(true);
}

void HlsPlayer::update() {
    if (scrub_active_.load() && SDL_TICKS_PASSED(SDL_GetTicks(), scrub_commit_at_ms_)) {
        double target = scrub_target_.load();
        scrub_active_.store(false);
        seek_target_.store(target);
        current_time_.store(target);
        seek_requested_.store(true);
    }
}

double HlsPlayer::display_time() const {
    return scrub_active_.load() ? scrub_target_.load() : current_time_.load();
}

void HlsPlayer::adjust_volume(float delta) {
    float v = volume_.load() + delta;
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    volume_.store(v);
}

bool HlsPlayer::load_playlist(void* session_ptr,
                              const std::string& master_url,
                              std::vector<Segment>& out_segs,
                              std::string& out_init_url,
                              double& out_dur) {
    out_segs.clear();
    out_init_url.clear();
    out_dur = 0.0;

    auto* session = static_cast<http::Session*>(session_ptr);
    std::string body;
    if (!session->get_string(master_url, body, "https://www.pornhub.com/", 15, &stop_flag_)) {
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
        if (!session->get_string(media_url, media_body, "https://www.pornhub.com/", 15, &stop_flag_)) {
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

#include <curl/curl.h>

namespace {

// Streaming HLS reader: downloads segments in a background thread using a
// single persistent Keep-Alive CURL handle and feeds bytes into a bounded
// queue as they arrive — zero wait for full 4-6 MB segments!
struct HlsStreamReader {
    CURL* curl = nullptr; // borrowed persistent Keep-Alive handle (reuses TCP+TLS across seeks!)
    const std::vector<HlsPlayer::Segment>* segs = nullptr;
    size_t start_idx = 0;
    const std::vector<uint8_t>* init_data = nullptr;

    std::atomic<bool>* stop_flag = nullptr;
    std::atomic<bool>* seek_flag = nullptr;

    std::mutex mtx;
    std::condition_variable cv_data;
    std::condition_variable cv_space;
    std::vector<uint8_t> ring;
    size_t rpos = 0;
    size_t wpos = 0;
    size_t count = 0;
    bool eof = false;
    std::string last_err;

    static constexpr size_t kRingCap = 4 * 1024 * 1024; // 4 MB streaming buffer
    std::thread dl_thread;

    HlsStreamReader() : ring(kRingCap) {}

    ~HlsStreamReader() {
        stop();
    }

    void start() {
        if (init_data && !init_data->empty()) {
            push_bytes(init_data->data(), init_data->size());
        }
        dl_thread = std::thread(&HlsStreamReader::download_loop, this);
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            eof = true;
        }
        cv_data.notify_all();
        cv_space.notify_all();
        if (dl_thread.joinable()) {
            dl_thread.join();
        }
    }

    bool cancelled() const {
        return (stop_flag && stop_flag->load(std::memory_order_relaxed)) ||
               (seek_flag && seek_flag->load(std::memory_order_relaxed));
    }

    bool push_bytes(const uint8_t* data, size_t len) {
        size_t off = 0;
        while (off < len) {
            std::unique_lock<std::mutex> lk(mtx);
            while (count >= kRingCap && !eof && !cancelled()) {
                cv_space.wait_for(lk, std::chrono::milliseconds(20));
            }
            if (eof || cancelled()) return false;
            size_t avail = kRingCap - count;
            size_t chunk = std::min(avail, len - off);
            size_t first = std::min(chunk, kRingCap - wpos);
            std::memcpy(ring.data() + wpos, data + off, first);
            if (chunk > first) {
                std::memcpy(ring.data(), data + off + first, chunk - first);
            }
            wpos = (wpos + chunk) % kRingCap;
            count += chunk;
            off += chunk;
            cv_data.notify_one();
        }
        return true;
    }

    int read_bytes(uint8_t* dst, int max_len) {
        std::unique_lock<std::mutex> lk(mtx);
        while (count == 0 && !eof && !cancelled()) {
            cv_data.wait_for(lk, std::chrono::milliseconds(20));
        }
        if (count == 0 || cancelled()) {
            return AVERROR_EOF;
        }
        size_t chunk = std::min(count, static_cast<size_t>(max_len));
        size_t first = std::min(chunk, kRingCap - rpos);
        std::memcpy(dst, ring.data() + rpos, first);
        if (chunk > first) {
            std::memcpy(dst + first, ring.data(), chunk - first);
        }
        rpos = (rpos + chunk) % kRingCap;
        count -= chunk;
        cv_space.notify_one();
        return static_cast<int>(chunk);
    }

    static size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
        auto* self = static_cast<HlsStreamReader*>(userdata);
        size_t total = size * nmemb;
        if (self->cancelled()) return 0;
        if (!self->push_bytes(reinterpret_cast<const uint8_t*>(ptr), total)) return 0;
        return total;
    }

    static int curl_xfer_cb(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
        auto* self = static_cast<HlsStreamReader*>(clientp);
        return self->cancelled() ? 1 : 0;
    }

    void download_loop() {
        bool owned_curl = false;
        if (!curl) {
            curl = curl_easy_init();
            owned_curl = true;
        }
        if (!curl) {
            std::lock_guard<std::mutex> lk(mtx);
            last_err = "curl_easy_init failed";
            eof = true;
            cv_data.notify_all();
            return;
        }

        curl_easy_setopt(curl, CURLOPT_USERAGENT,
                         "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                         "(KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36");
        curl_easy_setopt(curl, CURLOPT_COOKIE, "age_verified=1; accessAgeDisclaimerPH=1");
        curl_easy_setopt(curl, CURLOPT_REFERER, "https://www.pornhub.com/");
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
        curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 131072L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, this);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, curl_xfer_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, this);

        for (size_t idx = start_idx; idx < segs->size() && !cancelled(); ++idx) {
            curl_easy_setopt(curl, CURLOPT_URL, (*segs)[idx].url.c_str());
            CURLcode res = curl_easy_perform(curl);
            long code = 0;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
            if (cancelled()) break;
            if (res != CURLE_OK || code < 200 || code >= 400) {
                std::lock_guard<std::mutex> lk(mtx);
                last_err = "seg " + std::to_string(idx) + " failed (" +
                           (res != CURLE_OK ? curl_easy_strerror(res) : ("HTTP " + std::to_string(code))) + ")";
                plog("stream: " + last_err);
                break;
            }
        }

        if (owned_curl) {
            curl_easy_cleanup(curl);
            curl = nullptr;
        }
        {
            std::lock_guard<std::mutex> lk(mtx);
            eof = true;
        }
        cv_data.notify_all();
    }
};

int avio_read_cb(void* opaque, uint8_t* buf, int buf_size) {
    auto* r = static_cast<HlsStreamReader*>(opaque);
    if (r->cancelled()) return AVERROR_EOF;
    return r->read_bytes(buf, buf_size);
}

} // namespace

bool HlsPlayer::play_from_segment(void* curl_handle, const std::vector<Segment>& segs, size_t start_idx,
                                  double skip_within_seg,
                                  const std::vector<uint8_t>& init_data, std::string& out_err) {
    if (start_idx >= segs.size()) { out_err = "invalid segment index"; return false; }

    bool is_fmp4 = !init_data.empty();

    HlsStreamReader reader;
    reader.curl = static_cast<CURL*>(curl_handle);
    reader.segs = &segs;
    reader.start_idx = start_idx;
    reader.init_data = &init_data;
    reader.stop_flag = &stop_flag_;
    reader.seek_flag = &seek_requested_;
    reader.start();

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
    // fMP4 has moov right at byte 0 (1 KB), so 128 KB probe is instant (<5ms)!
    fmt_ctx->probesize = is_fmp4 ? (128 * 1024) : (512 * 1024);
    fmt_ctx->max_analyze_duration = is_fmp4 ? 500000 : 1500000;

    set_status("Opening stream...");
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
    // Single-threaded H.264 on PS4 (OpenOrbis deadlocks in avcodec_open2 with thread_count > 1;
    // single Jaguar core already decodes at ~6.5ms/frame = 135fps!)
    vctx->thread_count = 1;
    vctx->flags2 |= AV_CODEC_FLAG2_FAST;
    vctx->skip_loop_filter = AVDISCARD_NONREF;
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
    bool skipping = (skip_within_seg > 0.35);
    if (skipping) {
        vctx->skip_frame = AVDISCARD_NONREF;
        set_status("Seeking...");
    }
    Uint32 wall_start_ms = SDL_GetTicks();
    Uint32 pause_accum_ms = 0;

    if (!skipping) {
        state_.store(paused_.load() ? State::Paused : State::Playing);
        set_status("");
    }

    while (!stop_flag_.load() && !seek_requested_.load()) {
        if (paused_.load()) {
            Uint32 p0 = SDL_GetTicks();
            while (paused_.load() && !stop_flag_.load() && !seek_requested_.load()) {
                SDL_Delay(15);
            }
            pause_accum_ms += (SDL_GetTicks() - p0);
            if (stop_flag_.load() || seek_requested_.load()) break;
        }

        // Only throttle if audio queue is huge (> 8s) so fMP4 audio bursts never stall video
        if (audio_dev_ != 0 && !skipping) {
            while (SDL_GetQueuedAudioSize(audio_dev_) > 48000 * 2 * 2 * 8 &&
                   !stop_flag_.load() && !seek_requested_.load() && !paused_.load()) {
                SDL_Delay(10);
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

                    // Compute PTS and handle exact sub-segment fast-skip + 1.0x pacing
                    int64_t pts = frame->best_effort_timestamp;
                    bool drop_publish = false;
                    if (pts != AV_NOPTS_VALUE) {
                        double pts_sec = pts * av_q2d(v_tb);
                        Uint32 now_ms = SDL_GetTicks();
                        if (!have_first_pts) {
                            have_first_pts = true;
                            first_pts_sec = pts_sec;
                            wall_start_ms = now_ms;
                            pause_accum_ms = 0;
                        }
                        double rel = pts_sec - first_pts_sec;

                        if (skipping) {
                            if (rel < skip_within_seg - 0.20) {
                                // Still fast-skipping inside segment to reach exact seek target
                                continue;
                            }
                            // Reached exact seek target! Reset wall clock here and resume normal decode
                            skipping = false;
                            vctx->skip_frame = AVDISCARD_DEFAULT;
                            first_pts_sec = pts_sec;
                            seg_base_sec = segs[start_idx].start_sec + rel;
                            wall_start_ms = now_ms;
                            pause_accum_ms = 0;
                            rel = 0.0;
                            if (audio_dev_ != 0) SDL_ClearQueuedAudio(audio_dev_);
                            state_.store(paused_.load() ? State::Paused : State::Playing);
                            set_status("");
                        }

                        double elapsed = static_cast<double>(now_ms - wall_start_ms - pause_accum_ms) / 1000.0;
                        double diff = rel - elapsed;

                        // Resync clock on genuine timestamp discontinuity
                        if (diff > 2.0 || diff < -2.0) {
                            first_pts_sec = pts_sec;
                            wall_start_ms = now_ms;
                            pause_accum_ms = 0;
                            rel = 0.0;
                            diff = 0.0;
                        }

                        current_time_.store(seg_base_sec + rel);

                        // Bounded sleep in fine 5ms slices for low-jitter 30/60fps pacing
                        int waited_ms = 0;
                        while (diff > 0.002 && waited_ms < 500 &&
                               !stop_flag_.load() && !seek_requested_.load() && !paused_.load()) {
                            int sleep_ms = std::min(5, static_cast<int>(diff * 1000.0));
                            if (sleep_ms < 1) sleep_ms = 1;
                            SDL_Delay(static_cast<Uint32>(sleep_ms));
                            waited_ms += sleep_ms;
                            now_ms = SDL_GetTicks();
                            elapsed = static_cast<double>(now_ms - wall_start_ms - pause_accum_ms) / 1000.0;
                            diff = rel - elapsed;
                        }

                        if (diff < -0.15) {
                            vctx->skip_frame = AVDISCARD_NONREF;
                            drop_publish = true;
                        } else if (diff > -0.05) {
                            vctx->skip_frame = AVDISCARD_DEFAULT;
                        }
                    }

                    if (drop_publish) continue;

                    // Zero-copy fast path when decoder outputs YUV420P directly (99.9% of H.264)
                    AVFrame* src_yuv = frame;
                    if (frame->format != AV_PIX_FMT_YUV420P) {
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
                        src_yuv = yuv_frame;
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
                        if (src_yuv->linesize[0] == w) {
                            std::memcpy(latest_frame_.y.data(), src_yuv->data[0], y_sz);
                        } else {
                            for (int r = 0; r < h; ++r) {
                                std::memcpy(latest_frame_.y.data() + r * w,
                                            src_yuv->data[0] + r * src_yuv->linesize[0], w);
                            }
                        }
                        if (src_yuv->linesize[1] == w / 2 && src_yuv->linesize[2] == w / 2) {
                            std::memcpy(latest_frame_.u.data(), src_yuv->data[1], uv_sz);
                            std::memcpy(latest_frame_.v.data(), src_yuv->data[2], uv_sz);
                        } else {
                            for (int r = 0; r < h / 2; ++r) {
                                std::memcpy(latest_frame_.u.data() + r * (w / 2),
                                            src_yuv->data[1] + r * src_yuv->linesize[1], w / 2);
                                std::memcpy(latest_frame_.v.data() + r * (w / 2),
                                            src_yuv->data[2] + r * src_yuv->linesize[2], w / 2);
                            }
                        }
                        ++latest_frame_.serial;
                    }
                }
            }
        } else if (pkt->stream_index == audio_idx && actx && swr && audio_dev_ != 0 && !skipping) {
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
                        float vol = volume_.load(std::memory_order_relaxed);
                        if (vol < 0.99f) {
                            auto* samples = reinterpret_cast<int16_t*>(audio_out.data());
                            int total_s = converted * 2;
                            for (int s = 0; s < total_s; ++s) {
                                samples[s] = static_cast<int16_t>(samples[s] * vol);
                            }
                        }
                        SDL_QueueAudio(audio_dev_, audio_out.data(),
                                       static_cast<Uint32>(converted * 2 * 2));
                    }
                }
            }
        }

        av_packet_unref(pkt);
    }

    reader.stop();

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
    http::Session playlist_session;
    std::vector<Segment> segs;
    std::string init_url;
    double total_dur = 0.0;
    if (!load_playlist(&playlist_session, hls_url, segs, init_url, total_dur)) {
        plog("load_playlist failed: " + hls_url);
        if (!stop_flag_.load()) {
            state_.store(State::Error);
            set_status("Failed to load HLS stream");
        }
        return;
    }

    std::vector<uint8_t> init_data;
    if (!init_url.empty()) {
        set_status("Loading stream...");
        std::string ierr;
        if (!playlist_session.get_bytes(init_url, init_data, "https://www.pornhub.com/", 20, &stop_flag_, &ierr)) {
            plog("init segment download failed: " + ierr);
            if (!stop_flag_.load()) {
                state_.store(State::Error);
                set_status("Error: init segment failed (" + ierr + ")");
            }
            return;
        }
    }

    // Persistent Keep-Alive CURL handle reused across ALL segments & ALL seeks!
    CURL* stream_curl = curl_easy_init();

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
        double skip_in_seg = std::max(0.0, target - segs[seg_idx].start_sec);
        current_time_.store(target);
        state_.store(State::Loading);
        set_status(skip_in_seg > 0.35 ? "Seeking..." : "Buffering...");

        std::string play_err;
        if (!play_from_segment(stream_curl, segs, seg_idx, skip_in_seg, init_data, play_err)) {
            if (seek_requested_.load() && !stop_flag_.load()) {
                // Interrupted by a newer seek while opening/probing — jump straight to new target!
                target = seek_target_.load();
                continue;
            }
            if (!stop_flag_.load()) {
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

    if (stream_curl) {
        curl_easy_cleanup(stream_curl);
    }
}

void HlsPlayer::render(SDL_Renderer* renderer, int win_w, int win_h) {
    bool have_new = false;
    {
        std::lock_guard<std::mutex> lk(frame_mtx_);
        if (latest_frame_.serial != uploaded_serial_ &&
            latest_frame_.width > 0 && latest_frame_.height > 0) {
            std::swap(upload_frame_, latest_frame_);
            uploaded_serial_ = upload_frame_.serial;
            latest_frame_.serial = uploaded_serial_; // prevent swap ping-pong!
            have_new = true;
        }
    }

    if (have_new) {
        if (!video_tex_ || tex_w_ != upload_frame_.width || tex_h_ != upload_frame_.height) {
            if (video_tex_) SDL_DestroyTexture(video_tex_);
            video_tex_ = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_IYUV,
                                           SDL_TEXTUREACCESS_STREAMING,
                                           upload_frame_.width, upload_frame_.height);
            tex_w_ = upload_frame_.width;
            tex_h_ = upload_frame_.height;
        }
        if (video_tex_) {
            SDL_UpdateYUVTexture(video_tex_, nullptr,
                                 upload_frame_.y.data(), tex_w_,
                                 upload_frame_.u.data(), tex_w_ / 2,
                                 upload_frame_.v.data(), tex_w_ / 2);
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
