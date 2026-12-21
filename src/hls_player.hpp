#pragma once

#include "vr_renderer.hpp"

#include <SDL.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class HlsPlayer {
public:
    HlsPlayer();
    ~HlsPlayer();

    enum class State {
        Idle,
        Loading,
        Playing,
        Paused,
        Ended,
        Error
    };

    void play(const std::string& hls_url, double start_sec = 0.0);
    void stop();

    void toggle_pause();
    void set_paused(bool p);
    bool is_paused() const { return paused_.load(); }

    void seek_relative(double delta_sec);
    void seek_to(double target_sec);
    void update(); // call once per frame on main thread to commit debounced seeks

    bool is_scrubbing() const { return scrub_active_.load(); }
    double display_time() const;

    void adjust_volume(float delta);
    float volume() const { return volume_.load(); }

    State state() const { return state_.load(); }
    double current_time() const { return current_time_.load(); }
    double duration() const { return duration_.load(); }
    std::string status_text() const;

    // Must be called on the main SDL render thread
    void render(SDL_Renderer* renderer, int win_w, int win_h);

    VrRenderer& vr() { return vr_; }
    const VrRenderer& vr() const { return vr_; }

    struct Segment {
        std::string url;
        double start_sec = 0.0;
        double duration = 0.0;
    };

private:
    struct VideoFrame {
        int width = 0;
        int height = 0;
        double pts_sec = 0.0;
        double stream_time_sec = 0.0;
        std::vector<uint8_t> y;
        std::vector<uint8_t> u;
        std::vector<uint8_t> v;
    };

    void worker_thread(std::string hls_url, double start_sec);
    bool load_playlist(void* curl_handle, const std::string& master_url, std::vector<Segment>& out_segs,
                       std::string& out_init_url, double& out_dur);
    bool play_from_segment(void* curl_handle, const std::vector<Segment>& segs, size_t start_idx,
                           double skip_within_seg,
                           const std::vector<uint8_t>& init_data, std::string& out_err);

    void set_status(const std::string& s);

    std::thread worker_;
    std::atomic<bool> stop_flag_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> seek_requested_{false};
    std::atomic<double> seek_target_{0.0};

    // Debounced scrub state (main thread)
    std::atomic<bool> scrub_active_{false};
    std::atomic<double> scrub_target_{0.0};
    Uint32 scrub_commit_at_ms_ = 0;

    std::atomic<State> state_{State::Idle};
    std::atomic<double> current_time_{0.0};
    std::atomic<double> duration_{0.0};
    std::atomic<float> volume_{1.0f};

    mutable std::mutex status_mtx_;
    std::string status_text_;

    // Decoded YUV420P lookahead queue (Core 4 -> Core 0 VSync presenter)
    std::mutex frame_mtx_;
    std::condition_variable frame_space_cv_;
    std::deque<VideoFrame> frame_queue_;
    VideoFrame upload_frame_;

    // Presentation clock (main render thread, Core 0)
    bool clock_started_ = false;
    double clock_first_pts_ = 0.0;
    Uint32 clock_start_ms_ = 0;
    Uint32 clock_pause_start_ms_ = 0;
    bool clock_was_paused_ = false;
    std::atomic<bool> clock_reset_{true};

    SDL_Texture* video_tex_ = nullptr;
    int tex_w_ = 0;
    int tex_h_ = 0;

    SDL_AudioDeviceID audio_dev_ = 0;
    VrRenderer vr_;
};
