#include "thumb_cache.hpp"
#include "http_client.hpp"
#include "platform.hpp"

#include <SDL_image.h>

ThumbCache::~ThumbCache() {
    stop();
}

void ThumbCache::start(int num_workers) {
    if (running_.load()) return;
    running_.store(true);
    for (int i = 0; i < num_workers; ++i) {
        workers_.emplace_back(&ThumbCache::worker_loop, this);
    }
}

void ThumbCache::stop() {
    if (!running_.load()) return;
    running_.store(false);
    req_cv_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
    clear();
}

void ThumbCache::cancel_pending() {
    std::lock_guard<std::mutex> lk(req_mtx_);
    for (const auto& url : req_queue_) {
        requested_.erase(url);
    }
    req_queue_.clear();
}

void ThumbCache::clear() {
    {
        std::lock_guard<std::mutex> lk(req_mtx_);
        req_queue_.clear();
        requested_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(up_mtx_);
        for (auto& u : upload_queue_) {
            if (u.surface) SDL_FreeSurface(u.surface);
        }
        upload_queue_.clear();
    }
    for (auto& kv : textures_) {
        if (kv.second) SDL_DestroyTexture(kv.second);
    }
    textures_.clear();
}

SDL_Texture* ThumbCache::get(SDL_Renderer*, const std::string& url) {
    if (url.empty()) return nullptr;
    auto it = textures_.find(url);
    if (it != textures_.end()) {
        return it->second;
    }

    std::lock_guard<std::mutex> lk(req_mtx_);
    if (!requested_.count(url)) {
        requested_.insert(url);
        req_queue_.push_back(url);
        req_cv_.notify_one();
    }
    return nullptr;
}

void ThumbCache::pump_uploads(SDL_Renderer* renderer, int max_per_frame) {
    int count = 0;
    while (count < max_per_frame) {
        PendingUpload item;
        {
            std::lock_guard<std::mutex> lk(up_mtx_);
            if (upload_queue_.empty()) break;
            item = upload_queue_.front();
            upload_queue_.pop_front();
        }
        if (item.surface) {
            SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer, item.surface);
            SDL_FreeSurface(item.surface);
            if (tex) {
                auto it = textures_.find(item.url);
                if (it != textures_.end() && it->second) {
                    SDL_DestroyTexture(it->second);
                }
                textures_[item.url] = tex;
            }
        }
        ++count;
    }
}

void ThumbCache::worker_loop() {
    platform::pin_current_thread(5); // Core 5: background thumbnails
    // Persistent Keep-Alive HTTPS session per worker: reuses TCP+TLS across all thumbnails!
    http::Session session;
    std::vector<uint8_t> bytes;
    bytes.reserve(32768);

    while (running_.load()) {
        std::string url;
        {
            std::unique_lock<std::mutex> lk(req_mtx_);
            req_cv_.wait(lk, [&]() { return !running_.load() || !req_queue_.empty(); });
            if (!running_.load()) break;
            url = std::move(req_queue_.front());
            req_queue_.pop_front();
        }

        if (!session.get_bytes(url, bytes, "https://www.pornhub.com/", 12, nullptr)) {
            continue;
        }
        if (!running_.load() || bytes.empty()) continue;

        SDL_RWops* rw = SDL_RWFromConstMem(bytes.data(), static_cast<int>(bytes.size()));
        if (!rw) continue;
        SDL_Surface* surf = IMG_Load_RW(rw, 1);
        if (!surf) continue;

        std::lock_guard<std::mutex> lk(up_mtx_);
        upload_queue_.push_back({std::move(url), surf});
    }
}
