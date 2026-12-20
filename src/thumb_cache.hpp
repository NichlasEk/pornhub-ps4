#pragma once

#include <SDL.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class ThumbCache {
public:
    ThumbCache() = default;
    ~ThumbCache();

    void start(int num_workers = 3);
    void stop();

    // Call from main thread: returns cached texture or nullptr (and queues download if not yet queued)
    SDL_Texture* get(SDL_Renderer* renderer, const std::string& url);

    // Call from main thread once per frame to convert downloaded surfaces into textures
    void pump_uploads(SDL_Renderer* renderer, int max_per_frame = 4);

    // Clear texture cache & pending downloads (e.g. when switching tabs)
    void clear();

    // Drop pending downloads without destroying cached GPU textures (e.g. when starting video playback)
    void cancel_pending();

private:
    struct PendingUpload {
        std::string url;
        SDL_Surface* surface = nullptr;
    };

    void worker_loop();

    std::atomic<bool> running_{false};
    std::vector<std::thread> workers_;

    std::mutex req_mtx_;
    std::condition_variable req_cv_;
    std::deque<std::string> req_queue_;
    std::unordered_set<std::string> requested_;

    std::mutex up_mtx_;
    std::deque<PendingUpload> upload_queue_;

    std::unordered_map<std::string, SDL_Texture*> textures_;
};
