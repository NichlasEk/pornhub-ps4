#pragma once

#include "hls_player.hpp"
#include "osk.hpp"
#include "pornhub.hpp"
#include "storage.hpp"
#include "thumb_cache.hpp"

#include <SDL.h>
#include <SDL_ttf.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class App {
public:
    App();
    ~App();

    bool init(SDL_Renderer* renderer);
    void shutdown();

    void handle_event(const SDL_Event& ev);
    void update();
    void render();

    bool should_quit() const { return quit_; }

private:
    enum class Tab {
        Popular = 0,
        Latest,
        TopRated,
        Categories,
        Search,
        Favorites,
        History,
        Count
    };

    enum class Screen {
        Browse,
        Player
    };

    void switch_tab(Tab t);
    void start_fetch_feed();
    void cancel_feed_fetch();
    void open_video(const pornhub::VideoItem& item);
    void close_player();
    void cycle_quality();
    void cycle_vr_mode();
    void recenter_vr();

    void on_nav(int dx, int dy);
    void on_confirm();
    void on_back();
    void on_favorite();
    void on_search_or_quality();
    void on_tab_step(int delta);
    void on_page_step(int delta);
    bool is_paginated_tab() const;

    void render_header();
    void render_browse_grid();
    void render_categories_grid();
    void render_player();
    void render_footer();

    void draw_text(TTF_Font* font, const std::string& text, int x, int y,
                   SDL_Color color, int max_w = 0);
    void draw_text_centered(TTF_Font* font, const std::string& text,
                            const SDL_Rect& box, SDL_Color color);
    void clear_text_cache();
    void show_toast(const std::string& msg, Uint32 duration_ms = 1800);

    struct CachedText {
        SDL_Texture* tex = nullptr;
        int w = 0;
        int h = 0;
    };
    const CachedText* get_cached_text(TTF_Font* font, const std::string& text,
                                      SDL_Color color, int max_w);
    std::unordered_map<std::string, CachedText> text_cache_;

    std::string toast_msg_;
    Uint32 toast_until_ = 0;

    SDL_Renderer* renderer_ = nullptr;
    TTF_Font* font_regular_ = nullptr;
    TTF_Font* font_bold_ = nullptr;
    TTF_Font* font_small_ = nullptr;
    TTF_Font* font_logo_ = nullptr;

    static constexpr int kWidth = 1920;
    static constexpr int kHeight = 1080;

    bool quit_ = false;
    Screen screen_ = Screen::Browse;
    Tab tab_ = Tab::Popular;

    int page_ = 1;
    int selected_idx_ = 0;
    int scroll_row_ = 0;
    int pagination_focus_ = 0; // 0 = grid, 1 = Prev Page, 2 = Next Page
    int last_priority_row_ = -1;

    // Categories browsing state
    bool in_category_feed_ = false;
    int selected_cat_idx_ = 0;
    pornhub::Category active_category_{};

    // Search state
    std::string search_query_;
    OnScreenKeyboard osk_;

    // Feed items & async loader
    std::vector<pornhub::VideoItem> items_;
    std::string feed_status_;
    bool feed_loading_ = false;

    std::thread feed_thread_;
    std::atomic<bool> feed_cancel_{false};
    std::mutex feed_mtx_;
    bool feed_ready_ = false;
    bool feed_ok_ = false;
    std::vector<pornhub::VideoItem> pending_items_;

    // Video player & async details loader
    HlsPlayer player_;
    pornhub::VideoItem current_video_item_;
    pornhub::VideoDetails current_details_;
    int quality_idx_ = 0;
    bool details_loading_ = false;
    std::string player_error_;
    Uint32 osd_visible_until_ = 0;

    std::thread details_thread_;
    std::atomic<bool> details_cancel_{false};
    std::mutex details_mtx_;
    bool details_ready_ = false;
    bool details_ok_ = false;
    pornhub::VideoDetails pending_details_;

    // Thumbnails & persistence
    ThumbCache thumbs_;
    storage::UserStore store_;

    // Controller stick debounce & trigger edge latches
    Uint32 last_stick_move_ = 0;
    bool l2_held_ = false;
    bool r2_held_ = false;

    // VR camera look state (right stick, mouse drag, DS4 gyro)
    float rstick_x_ = 0.0f;
    float rstick_y_ = 0.0f;
    bool mouse_dragging_ = false;
    bool vr_gyro_enabled_ = false;
    Uint32 last_update_ms_ = 0;
};
