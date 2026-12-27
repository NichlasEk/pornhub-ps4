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
        workers_.emplace_back(&ThumbCache::worker_loop, this, i);
    }
}

void ThumbCache::stop() {
    if (!running_.load()) return;
    running_.store(false);
    {
        std::lock_guard<std::mutex> lk(req_mtx_);
        if (cur_cancel_) cur_cancel_->store(true, std::memory_order_relaxed);
    }
    req_cv_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
    clear();
}

void ThumbCache::cancel_pending() {
    std::lock_guard<std::mutex> lk(req_mtx_);
    ++generation_;
    if (cur_cancel_) cur_cancel_->store(true, std::memory_order_relaxed);
    cur_cancel_ = std::make_shared<std::atomic<bool>>(false);
    req_queue_.clear();
    requested_.clear();
}

void ThumbCache::clear() {
    {
        std::lock_guard<std::mutex> lk(req_mtx_);
        ++generation_;
        if (cur_cancel_) cur_cancel_->store(true, std::memory_order_relaxed);
        cur_cancel_ = std::make_shared<std::atomic<bool>>(false);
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

void ThumbCache::set_visible_urls(const std::vector<std::string>& visible_urls) {
    std::lock_guard<std::mutex> lk(req_mtx_);
    // Drop queued (not yet started) off-screen URLs so visible ones always download first
    for (const auto& url : req_queue_) {
        requested_.erase(url);
    }
    req_queue_.clear();

    bool added = false;
    for (const auto& url : visible_urls) {
        if (url.empty()) continue;
        if (textures_.find(url) != textures_.end()) continue;
        if (requested_.insert(url).second) {
            req_queue_.push_back(url);
            added = true;
        }
    }
    if (added) {
        req_cv_.notify_all();
    }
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
    uint64_t active_gen = 0;
    {
        std::lock_guard<std::mutex> lk(req_mtx_);
        active_gen = generation_;
    }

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
            if (item.generation != active_gen) {
                SDL_FreeSurface(item.surface);
                continue;
            }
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

void ThumbCache::worker_loop(int worker_idx) {
    // Spread thumbnail workers across cores 1..5 so TLS + JPEG decoding runs in parallel on PS4
    platform::pin_current_thread(1 + (worker_idx % 5));
    // Persistent Keep-Alive HTTPS session per worker: reuses TCP+TLS across thumbnails
    http::Session session;
    std::vector<uint8_t> bytes;
    bytes.reserve(32768);

    while (running_.load()) {
        std::string url;
        uint64_t my_gen = 0;
        std::shared_ptr<std::atomic<bool>> cancel_tok;
        {
            std::unique_lock<std::mutex> lk(req_mtx_);
            req_cv_.wait(lk, [&]() { return !running_.load() || !req_queue_.empty(); });
            if (!running_.load()) break;
            url = std::move(req_queue_.front());
            req_queue_.pop_front();
            my_gen = generation_;
            cancel_tok = cur_cancel_;
        }

        if (!session.get_bytes(url, bytes, "https://www.pornhub.com/", 8, cancel_tok.get())) {
            // If aborted by cancel_pending()/clear(), allow re-requesting later
            if (cancel_tok && cancel_tok->load(std::memory_order_relaxed)) {
                std::lock_guard<std::mutex> lk(req_mtx_);
                if (my_gen == generation_) {
                    requested_.erase(url);
                }
            }
            continue;
        }
        if (!running_.load() || bytes.empty()) continue;
        if (cancel_tok && cancel_tok->load(std::memory_order_relaxed)) continue;

        SDL_RWops* rw = SDL_RWFromConstMem(bytes.data(), static_cast<int>(bytes.size()));
        if (!rw) continue;
        SDL_Surface* surf = IMG_Load_RW(rw, 1);
        if (!surf) continue;

        if (cancel_tok && cancel_tok->load(std::memory_order_relaxed)) {
            SDL_FreeSurface(surf);
            continue;
        }

        std::lock_guard<std::mutex> lk(up_mtx_);
        upload_queue_.push_back({std::move(url), surf, my_gen});
    }
}
