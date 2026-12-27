#include "app.hpp"
#include "platform.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

static const char* kTabNames[] = {
    "Popular", "Latest", "Top Rated", "Categories", "Search", "Favorites", "History"
};

static std::string format_time(double sec) {
    if (sec < 0.0) sec = 0.0;
    int total = static_cast<int>(sec);
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    char buf[32];
    if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", h, m, s);
    } else {
        std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
    }
    return buf;
}

App::App() = default;

App::~App() {
    shutdown();
}

bool App::init(SDL_Renderer* renderer) {
    renderer_ = renderer;
    SDL_RenderSetLogicalSize(renderer_, kWidth, kHeight);

    std::string font_reg = platform::assets_dir() + "/fonts/NotoSans-Regular.ttf";
    std::string font_bld = platform::assets_dir() + "/fonts/NotoSans-Bold.ttf";

    font_regular_ = TTF_OpenFont(font_reg.c_str(), 24);
    font_bold_    = TTF_OpenFont(font_bld.c_str(), 26);
    font_small_   = TTF_OpenFont(font_reg.c_str(), 19);
    font_logo_    = TTF_OpenFont(font_bld.c_str(), 40);

    if (!font_regular_ || !font_bold_) {
        std::fprintf(stderr, "Failed to load fonts from %s: %s\n",
                     font_reg.c_str(), TTF_GetError());
        return false;
    }

    store_.load();
    thumbs_.start(6);
    switch_tab(Tab::Popular);
    return true;
}

void App::shutdown() {
    cancel_feed_fetch();
    close_player();
    thumbs_.stop();
    clear_text_cache();

    if (font_regular_) { TTF_CloseFont(font_regular_); font_regular_ = nullptr; }
    if (font_bold_)    { TTF_CloseFont(font_bold_);    font_bold_ = nullptr; }
    if (font_small_)   { TTF_CloseFont(font_small_);   font_small_ = nullptr; }
    if (font_logo_)    { TTF_CloseFont(font_logo_);    font_logo_ = nullptr; }
}

void App::cancel_feed_fetch() {
    feed_cancel_.store(true);
    if (feed_thread_.joinable()) {
        feed_thread_.join();
    }
    feed_cancel_.store(false);
    feed_loading_ = false;
}

void App::switch_tab(Tab t) {
    tab_ = t;
    page_ = 1;
    selected_idx_ = 0;
    scroll_row_ = 0;
    pagination_focus_ = 0;
    last_priority_row_ = -1;
    in_category_feed_ = false;

    if (tab_ == Tab::Categories) {
        cancel_feed_fetch();
        items_.clear();
        feed_status_.clear();
        return;
    }
    if (tab_ == Tab::Favorites) {
        cancel_feed_fetch();
        items_ = store_.favorites();
        feed_status_ = items_.empty() ? "No favorites yet. Press [Square] / [F] on a video to save it." : "";
        return;
    }
    if (tab_ == Tab::History) {
        cancel_feed_fetch();
        items_ = store_.history();
        feed_status_ = items_.empty() ? "No watch history yet." : "";
        return;
    }
    if (tab_ == Tab::Search) {
        cancel_feed_fetch();
        if (search_query_.empty()) {
            items_.clear();
            feed_status_ = "Press [Triangle] / [S] to search.";
            osk_.open("");
            return;
        }
    }

    start_fetch_feed();
}

void App::start_fetch_feed() {
    cancel_feed_fetch();
    thumbs_.clear();
    items_.clear();
    selected_idx_ = 0;
    scroll_row_ = 0;
    pagination_focus_ = 0;
    last_priority_row_ = -1;
    feed_loading_ = true;
    feed_status_ = "Loading page " + std::to_string(page_) + "...";

    {
        std::lock_guard<std::mutex> lk(feed_mtx_);
        feed_ready_ = false;
        feed_ok_ = false;
        pending_items_.clear();
    }

    Tab t = tab_;
    int p = page_;
    bool in_cat = in_category_feed_;
    pornhub::Category cat = active_category_;
    std::string q = search_query_;

    feed_thread_ = std::thread([this, t, p, in_cat, cat, q]() {
        std::vector<pornhub::VideoItem> fetched;
        bool ok = false;
        if (t == Tab::Popular) {
            ok = pornhub::fetch_popular(p, fetched, &feed_cancel_);
        } else if (t == Tab::Latest) {
            ok = pornhub::fetch_latest(p, fetched, &feed_cancel_);
        } else if (t == Tab::TopRated) {
            ok = pornhub::fetch_top_rated(p, fetched, &feed_cancel_);
        } else if (t == Tab::Categories && in_cat) {
            ok = pornhub::fetch_category(cat, p, fetched, &feed_cancel_);
        } else if (t == Tab::Search && !q.empty()) {
            ok = pornhub::search_videos(q, p, fetched, &feed_cancel_);
        }

        std::lock_guard<std::mutex> lk(feed_mtx_);
        pending_items_ = std::move(fetched);
        feed_ok_ = ok;
        feed_ready_ = true;
    });
}

void App::open_video(const pornhub::VideoItem& item) {
    close_player();
    thumbs_.cancel_pending();
    screen_ = Screen::Player;
    current_video_item_ = item;
    current_details_ = pornhub::VideoDetails{};
    quality_idx_ = 0;
    details_loading_ = true;
    player_error_.clear();
    osd_visible_until_ = SDL_GetTicks() + 6000;

    store_.add_history(item);

    {
        std::lock_guard<std::mutex> lk(details_mtx_);
        details_ready_ = false;
        details_ok_ = false;
        pending_details_ = pornhub::VideoDetails{};
    }

    details_cancel_.store(false);
    std::string vkey = item.vkey;
    details_thread_ = std::thread([this, vkey]() {
        pornhub::VideoDetails det;
        bool ok = pornhub::fetch_video_details(vkey, det, &details_cancel_);
        std::lock_guard<std::mutex> lk(details_mtx_);
        pending_details_ = std::move(det);
        details_ok_ = ok;
        details_ready_ = true;
    });
}

void App::close_player() {
    details_cancel_.store(true);
    if (details_thread_.joinable()) {
        details_thread_.join();
    }
    details_cancel_.store(false);
    details_loading_ = false;
    player_.stop();
    player_.vr().set_mode(VrMode::Off);
    rstick_x_ = 0.0f;
    rstick_y_ = 0.0f;
    mouse_dragging_ = false;
    screen_ = Screen::Browse;
}

void App::cycle_vr_mode() {
    player_.vr().cycle_mode();
    show_toast(std::string("VR Mode: ") + vr_mode_name(player_.vr().mode()), 2200);
    osd_visible_until_ = SDL_GetTicks() + 4500;
}

void App::recenter_vr() {
    if (!vr_mode_is_active(player_.vr().mode())) return;
    player_.vr().recenter();
    show_toast("VR View Recentered");
    osd_visible_until_ = SDL_GetTicks() + 2500;
}

void App::cycle_quality() {
    if (current_details_.qualities.size() <= 1) return;
    quality_idx_ = (quality_idx_ + 1) % static_cast<int>(current_details_.qualities.size());
    double pos = player_.current_time();
    player_.play(current_details_.qualities[quality_idx_].hls_url, pos);
    show_toast("Quality: " + current_details_.qualities[quality_idx_].label);
    osd_visible_until_ = SDL_GetTicks() + 4500;
}

void App::on_nav(int dx, int dy) {
    if (osk_.is_open()) {
        auto res = osk_.handle_nav(dx, dy, false, false, false, false, false);
        if (res == OnScreenKeyboard::Result::Submitted) {
            search_query_ = osk_.text();
            tab_ = Tab::Search;
            page_ = 1;
            start_fetch_feed();
        }
        return;
    }

    if (screen_ == Screen::Player) {
        osd_visible_until_ = SDL_GetTicks() + 4500;
        if (dx < 0) { player_.seek_relative(-15.0); show_toast("-15s"); }
        if (dx > 0) { player_.seek_relative(15.0);  show_toast("+15s"); }
        if (dy < 0) {
            player_.adjust_volume(0.10f);
            show_toast("Volume: " + std::to_string(static_cast<int>(std::round(player_.volume() * 100.0f))) + "%");
        }
        if (dy > 0) {
            player_.adjust_volume(-0.10f);
            show_toast("Volume: " + std::to_string(static_cast<int>(std::round(player_.volume() * 100.0f))) + "%");
        }
        return;
    }

    // Browse mode
    constexpr int kCols = 4;
    if (tab_ == Tab::Categories && !in_category_feed_) {
        int n = static_cast<int>(pornhub::get_categories().size());
        if (n == 0) return;
        int next = selected_cat_idx_ + dx + dy * kCols;
        if (next >= 0 && next < n) selected_cat_idx_ = next;
        return;
    }

    int n = static_cast<int>(items_.size());
    if (n == 0) return;

    if (pagination_focus_ != 0) {
        if (dy < 0) {
            pagination_focus_ = 0;
        } else if (dx < 0 && page_ > 1) {
            pagination_focus_ = 1;
        } else if (dx > 0) {
            pagination_focus_ = 2;
        }
        return;
    }

    int cur_row = selected_idx_ / kCols;
    int last_row = (n - 1) / kCols;
    if (dy > 0 && cur_row >= last_row && is_paginated_tab()) {
        pagination_focus_ = 2; // Focus "Next Page >"
        return;
    }

    int next = selected_idx_ + dx + dy * kCols;
    if (next < 0) next = 0;
    if (next >= n) next = n - 1;
    selected_idx_ = next;

    cur_row = selected_idx_ / kCols;
    if (cur_row < scroll_row_) scroll_row_ = cur_row;
    if (cur_row >= scroll_row_ + 3) scroll_row_ = cur_row - 2;
}

void App::on_confirm() {
    if (osk_.is_open()) {
        auto res = osk_.handle_nav(0, 0, true, false, false, false, false);
        if (res == OnScreenKeyboard::Result::Submitted) {
            search_query_ = osk_.text();
            tab_ = Tab::Search;
            page_ = 1;
            start_fetch_feed();
        }
        return;
    }

    if (screen_ == Screen::Player) {
        osd_visible_until_ = SDL_GetTicks() + 4500;
        player_.toggle_pause();
        return;
    }

    if (tab_ == Tab::Categories && !in_category_feed_) {
        const auto& cats = pornhub::get_categories();
        if (selected_cat_idx_ >= 0 && selected_cat_idx_ < static_cast<int>(cats.size())) {
            active_category_ = cats[selected_cat_idx_];
            in_category_feed_ = true;
            page_ = 1;
            start_fetch_feed();
        }
        return;
    }

    if (pagination_focus_ == 1) {
        on_page_step(-1);
        return;
    }
    if (pagination_focus_ == 2) {
        on_page_step(1);
        return;
    }

    if (selected_idx_ >= 0 && selected_idx_ < static_cast<int>(items_.size())) {
        open_video(items_[selected_idx_]);
    }
}

void App::on_back() {
    if (osk_.is_open()) {
        osk_.close();
        return;
    }
    if (screen_ == Screen::Player) {
        close_player();
        return;
    }
    if (tab_ == Tab::Categories && in_category_feed_) {
        in_category_feed_ = false;
        cancel_feed_fetch();
        items_.clear();
        return;
    }
}

void App::on_favorite() {
    if (osk_.is_open()) {
        osk_.handle_nav(0, 0, false, false, false, true, false);
        return;
    }
    if (screen_ == Screen::Player) {
        store_.toggle_favorite(current_video_item_);
        show_toast(store_.is_favorite(current_video_item_.vkey) ? "Added to Favorites" : "Removed from Favorites");
        osd_visible_until_ = SDL_GetTicks() + 4500;
        return;
    }
    if (selected_idx_ >= 0 && selected_idx_ < static_cast<int>(items_.size())) {
        store_.toggle_favorite(items_[selected_idx_]);
        if (tab_ == Tab::Favorites) {
            items_ = store_.favorites();
            if (selected_idx_ >= static_cast<int>(items_.size()) && selected_idx_ > 0) {
                --selected_idx_;
            }
        }
    }
}

void App::on_search_or_quality() {
    if (osk_.is_open()) {
        osk_.handle_nav(0, 0, false, false, true, false, false);
        return;
    }
    if (screen_ == Screen::Player) {
        cycle_quality();
        return;
    }
    osk_.open(search_query_);
}

void App::on_tab_step(int delta) {
    if (osk_.is_open()) return;
    if (screen_ == Screen::Player) {
        osd_visible_until_ = SDL_GetTicks() + 4500;
        player_.seek_relative(delta * 60.0);
        show_toast(delta > 0 ? "+60s" : "-60s");
        return;
    }
    int count = static_cast<int>(Tab::Count);
    int next = (static_cast<int>(tab_) + delta + count) % count;
    switch_tab(static_cast<Tab>(next));
}

bool App::is_paginated_tab() const {
    if (tab_ == Tab::Favorites || tab_ == Tab::History) return false;
    if (tab_ == Tab::Categories && !in_category_feed_) return false;
    if (tab_ == Tab::Search && search_query_.empty()) return false;
    return true;
}

void App::on_page_step(int delta) {
    if (osk_.is_open()) return;
    if (screen_ == Screen::Player) {
        // L2 / R2 switches to previous / next video in current list
        if (!items_.empty()) {
            int next_idx = selected_idx_ + delta;
            if (next_idx >= 0 && next_idx < static_cast<int>(items_.size())) {
                selected_idx_ = next_idx;
                open_video(items_[selected_idx_]);
            }
        }
        return;
    }
    if (!is_paginated_tab()) return;

    int next_page = std::max(1, page_ + delta);
    if (next_page != page_) {
        page_ = next_page;
        start_fetch_feed();
    }
}

void App::handle_event(const SDL_Event& ev) {
    if (ev.type == SDL_QUIT) {
        quit_ = true;
        return;
    }

    if (osk_.is_open() && ev.type == SDL_TEXTINPUT) {
        osk_.handle_text_input(ev.text.text);
        return;
    }

    if (ev.type == SDL_KEYDOWN) {
        if (osk_.is_open()) {
            auto res = osk_.handle_key(ev.key.keysym.sym);
            if (res == OnScreenKeyboard::Result::Submitted) {
                search_query_ = osk_.text();
                tab_ = Tab::Search;
                page_ = 1;
                start_fetch_feed();
            }
            return;
        }

        switch (ev.key.keysym.sym) {
            case SDLK_UP:    case SDLK_w: on_nav(0, -1); break;
            case SDLK_DOWN:  case SDLK_s:
                if (ev.key.keysym.sym == SDLK_s && screen_ == Screen::Browse) {
                    on_search_or_quality();
                } else {
                    on_nav(0, 1);
                }
                break;
            case SDLK_LEFT:  case SDLK_a: on_nav(-1, 0); break;
            case SDLK_RIGHT: case SDLK_d: on_nav(1, 0);  break;
            case SDLK_RETURN:
            case SDLK_KP_ENTER:
            case SDLK_SPACE:              on_confirm();  break;
            case SDLK_ESCAPE:
            case SDLK_BACKSPACE:          on_back();     break;
            case SDLK_f:                  on_favorite(); break;
            case SDLK_q:
                if (screen_ == Screen::Player) on_search_or_quality();
                else on_tab_step(-1);
                break;
            case SDLK_e:
            case SDLK_TAB:                on_tab_step(1); break;
            case SDLK_LEFTBRACKET:        on_tab_step(-1); break;
            case SDLK_RIGHTBRACKET:       on_tab_step(1); break;
            case SDLK_PAGEUP:             on_page_step(-1); break;
            case SDLK_PAGEDOWN:           on_page_step(1); break;
            case SDLK_v:
                if (screen_ == Screen::Player) cycle_vr_mode();
                break;
            case SDLK_r:
                if (screen_ == Screen::Player) recenter_vr();
                break;
            case SDLK_g:
                if (screen_ == Screen::Player && vr_mode_is_active(player_.vr().mode())) {
                    vr_gyro_enabled_ = !vr_gyro_enabled_;
                    show_toast(vr_gyro_enabled_ ? "DS4 Gyro Look: ON" : "DS4 Gyro Look: OFF");
                }
                break;
            case SDLK_EQUALS:
            case SDLK_KP_PLUS:
                if (screen_ == Screen::Player && vr_mode_is_active(player_.vr().mode())) {
                    player_.vr().adjust_fov(-5.0f);
                    show_toast("VR FOV: " + std::to_string(static_cast<int>(player_.vr().fov_deg())) + " deg");
                }
                break;
            case SDLK_MINUS:
            case SDLK_KP_MINUS:
                if (screen_ == Screen::Player && vr_mode_is_active(player_.vr().mode())) {
                    player_.vr().adjust_fov(5.0f);
                    show_toast("VR FOV: " + std::to_string(static_cast<int>(player_.vr().fov_deg())) + " deg");
                }
                break;
            case SDLK_j:
                if (screen_ == Screen::Player && vr_mode_is_active(player_.vr().mode()))
                    player_.vr().add_look_delta(-0.12f, 0.0f);
                break;
            case SDLK_l:
                if (screen_ == Screen::Player && vr_mode_is_active(player_.vr().mode()))
                    player_.vr().add_look_delta(0.12f, 0.0f);
                break;
            case SDLK_i:
                if (screen_ == Screen::Player && vr_mode_is_active(player_.vr().mode()))
                    player_.vr().add_look_delta(0.0f, 0.10f);
                break;
            case SDLK_k:
                if (screen_ == Screen::Player && vr_mode_is_active(player_.vr().mode()))
                    player_.vr().add_look_delta(0.0f, -0.10f);
                break;
            default: break;
        }
        return;
    }

    if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
        switch (ev.cbutton.button) {
            case SDL_CONTROLLER_BUTTON_DPAD_UP:    on_nav(0, -1); break;
            case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  on_nav(0,  1); break;
            case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  on_nav(-1, 0); break;
            case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: on_nav( 1, 0); break;
            case SDL_CONTROLLER_BUTTON_A:          on_confirm(); break;           // Cross
            case SDL_CONTROLLER_BUTTON_B:          on_back(); break;              // Circle
            case SDL_CONTROLLER_BUTTON_X:          on_favorite(); break;          // Square
            case SDL_CONTROLLER_BUTTON_Y:          on_search_or_quality(); break; // Triangle
            case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  on_tab_step(-1); break;     // L1
            case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: on_tab_step( 1); break;     // R1
            case SDL_CONTROLLER_BUTTON_RIGHTSTICK:
                if (screen_ == Screen::Player) cycle_vr_mode();
                break;
            case SDL_CONTROLLER_BUTTON_LEFTSTICK:
                if (screen_ == Screen::Player) recenter_vr();
                break;
            case SDL_CONTROLLER_BUTTON_TOUCHPAD:
            case SDL_CONTROLLER_BUTTON_BACK:
                if (screen_ == Screen::Player && vr_mode_is_active(player_.vr().mode())) {
                    vr_gyro_enabled_ = !vr_gyro_enabled_;
                    show_toast(vr_gyro_enabled_ ? "DS4 Gyro Look: ON" : "DS4 Gyro Look: OFF");
                }
                break;
            case SDL_CONTROLLER_BUTTON_START:
                if (osk_.is_open()) {
                    auto res = osk_.handle_nav(0, 0, false, false, false, false, true);
                    if (res == OnScreenKeyboard::Result::Submitted) {
                        search_query_ = osk_.text();
                        tab_ = Tab::Search;
                        page_ = 1;
                        start_fetch_feed();
                    }
                }
                break;
            default: break;
        }
        return;
    }

    if (ev.type == SDL_CONTROLLERAXISMOTION) {
        Uint32 now = SDL_GetTicks();
        if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) {
            if (ev.caxis.value > 16000 && !l2_held_) {
                l2_held_ = true;
                on_page_step(-1);
            } else if (ev.caxis.value < 8000) {
                l2_held_ = false;
            }
        } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
            if (ev.caxis.value > 16000 && !r2_held_) {
                r2_held_ = true;
                on_page_step(1);
            } else if (ev.caxis.value < 8000) {
                r2_held_ = false;
            }
        } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX && std::abs(ev.caxis.value) > 20000) {
            if (now - last_stick_move_ > 180) {
                last_stick_move_ = now;
                on_nav(ev.caxis.value > 0 ? 1 : -1, 0);
            }
        } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY && std::abs(ev.caxis.value) > 20000) {
            if (now - last_stick_move_ > 180) {
                last_stick_move_ = now;
                on_nav(0, ev.caxis.value > 0 ? 1 : -1);
            }
        } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_RIGHTX) {
            float v = static_cast<float>(ev.caxis.value) / 32767.0f;
            rstick_x_ = (std::fabs(v) > 0.14f) ? v : 0.0f;
        } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_RIGHTY) {
            float v = static_cast<float>(ev.caxis.value) / 32767.0f;
            rstick_y_ = (std::fabs(v) > 0.14f) ? v : 0.0f;
        }
        return;
    }

    if (screen_ == Screen::Player && vr_mode_is_active(player_.vr().mode())) {
        if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
            mouse_dragging_ = true;
        } else if (ev.type == SDL_MOUSEBUTTONUP && ev.button.button == SDL_BUTTON_LEFT) {
            mouse_dragging_ = false;
        } else if (ev.type == SDL_MOUSEMOTION && mouse_dragging_) {
            player_.vr().add_look_delta(ev.motion.xrel * 0.0045f, -ev.motion.yrel * 0.0045f);
        } else if (ev.type == SDL_MOUSEWHEEL) {
            player_.vr().adjust_fov(-ev.wheel.y * 4.0f);
            show_toast("VR FOV: " + std::to_string(static_cast<int>(player_.vr().fov_deg())) + " deg");
        } else if (ev.type == SDL_CONTROLLERSENSORUPDATE &&
                   ev.csensor.sensor == SDL_SENSOR_GYRO && vr_gyro_enabled_) {
            // Gyro data is in rad/s (x=pitch, y=yaw, z=roll); integrate at ~250Hz nominal step
            constexpr float kGyroDt = 1.0f / 200.0f;
            float dpitch = ev.csensor.data[0] * kGyroDt;
            float dyaw   = -ev.csensor.data[1] * kGyroDt;
            if (std::fabs(dyaw) > 0.0002f || std::fabs(dpitch) > 0.0002f) {
                player_.vr().add_look_delta(dyaw, dpitch);
            }
        }
    }
}

void App::update() {
    Uint32 now_ms = SDL_GetTicks();
    float dt = (last_update_ms_ > 0) ? std::min(0.1f, static_cast<float>(now_ms - last_update_ms_) / 1000.0f) : 0.016f;
    last_update_ms_ = now_ms;

    thumbs_.pump_uploads(renderer_, 6);
    if (screen_ == Screen::Player) {
        player_.update();
        if (vr_mode_is_active(player_.vr().mode()) && (rstick_x_ != 0.0f || rstick_y_ != 0.0f)) {
            constexpr float kLookSpeed = 1.85f; // rad/s
            player_.vr().add_look_delta(rstick_x_ * kLookSpeed * dt, -rstick_y_ * kLookSpeed * dt);
        }
    }

    // Check async feed loader
    {
        std::lock_guard<std::mutex> lk(feed_mtx_);
        if (feed_ready_) {
            feed_ready_ = false;
            feed_loading_ = false;
            if (feed_ok_) {
                items_ = std::move(pending_items_);
                last_priority_row_ = -1;
                feed_status_.clear();
            } else {
                items_.clear();
                feed_status_ = "Failed to load videos. Check network connection.";
            }
        }
    }

    // Check async video details loader
    {
        std::lock_guard<std::mutex> lk(details_mtx_);
        if (details_ready_) {
            details_ready_ = false;
            details_loading_ = false;
            if (details_ok_ && !pending_details_.qualities.empty()) {
                current_details_ = std::move(pending_details_);
                // Default to 720p on PS4 with 5-core parallel pipeline (Triangle switches 1080p/720p/480p/240p)
                quality_idx_ = 0;
#ifdef __PS4__
                for (size_t i = 0; i < current_details_.qualities.size(); ++i) {
                    if (current_details_.qualities[i].height <= 720) {
                        quality_idx_ = static_cast<int>(i);
                        break;
                    }
                }
#endif
                player_.play(current_details_.qualities[quality_idx_].hls_url, 0.0);

                // Auto-enable VR 180 Pan if this video is VR (from metadata or VR category)
                bool from_vr_cat = (tab_ == Tab::Categories && in_category_feed_ && active_category_.name == "VR");
                if (current_details_.is_vr || from_vr_cat) {
                    player_.vr().set_mode(VrMode::Vr180_2D);
                    show_toast("VR Detected: VR 180 Pan ([R3 / V] for PSVR)", 3200);
                } else {
                    player_.vr().set_mode(VrMode::Off);
                }
                osd_visible_until_ = SDL_GetTicks() + 4500;
            } else {
                player_error_ = "Could not extract playable HLS stream for this video.";
            }
        }
    }
}

void App::clear_text_cache() {
    for (auto& kv : text_cache_) {
        if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    }
    text_cache_.clear();
}

void App::show_toast(const std::string& msg, Uint32 duration_ms) {
    toast_msg_ = msg;
    toast_until_ = SDL_GetTicks() + duration_ms;
}

const App::CachedText* App::get_cached_text(TTF_Font* font, const std::string& text,
                                            SDL_Color color, int max_w) {
    if (!font || text.empty()) return nullptr;
    if (text_cache_.size() > 240) {
        clear_text_cache();
    }
    std::string key;
    key.reserve(text.size() + 32);
    char hdr[48];
    std::snprintf(hdr, sizeof(hdr), "%p|%u|%u|%u|%d|",
                  static_cast<void*>(font), color.r, color.g, color.b, max_w);
    key.append(hdr);
    key.append(text);

    auto it = text_cache_.find(key);
    if (it != text_cache_.end()) {
        return &it->second;
    }

    SDL_Surface* surf = (max_w > 0)
        ? TTF_RenderUTF8_Blended_Wrapped(font, text.c_str(), color, static_cast<Uint32>(max_w))
        : TTF_RenderUTF8_Blended(font, text.c_str(), color);
    if (!surf) return nullptr;
    SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer_, surf);
    CachedText ct{tex, surf->w, surf->h};
    SDL_FreeSurface(surf);
    if (!tex) return nullptr;

    auto res = text_cache_.emplace(std::move(key), ct);
    return &res.first->second;
}

void App::draw_text(TTF_Font* font, const std::string& text, int x, int y,
                    SDL_Color color, int max_w) {
    const CachedText* ct = get_cached_text(font, text, color, max_w);
    if (!ct) return;
    SDL_Rect dst{x, y, ct->w, ct->h};
    SDL_RenderCopy(renderer_, ct->tex, nullptr, &dst);
}

void App::draw_text_centered(TTF_Font* font, const std::string& text,
                             const SDL_Rect& box, SDL_Color color) {
    const CachedText* ct = get_cached_text(font, text, color, 0);
    if (!ct) return;
    SDL_Rect dst{
        box.x + (box.w - ct->w) / 2,
        box.y + (box.h - ct->h) / 2,
        ct->w, ct->h
    };
    SDL_RenderCopy(renderer_, ct->tex, nullptr, &dst);
}

void App::render_header() {
    // Top bar background
    SDL_Rect bar{0, 0, kWidth, 88};
    SDL_SetRenderDrawColor(renderer_, 16, 16, 16, 255);
    SDL_RenderFillRect(renderer_, &bar);

    // Bottom divider
    SDL_SetRenderDrawColor(renderer_, 42, 42, 42, 255);
    SDL_Rect div{0, 87, kWidth, 2};
    SDL_RenderFillRect(renderer_, &div);

    // Pornhub Logo
    draw_text(font_logo_, "Porn", 36, 18, SDL_Color{255, 255, 255, 255});
    SDL_Rect hub_bg{134, 18, 92, 52};
    SDL_SetRenderDrawColor(renderer_, 255, 144, 0, 255);
    SDL_RenderFillRect(renderer_, &hub_bg);
    draw_text_centered(font_logo_, "hub", hub_bg, SDL_Color{0, 0, 0, 255});

    // Tabs
    int tx = 270;
    for (int i = 0; i < static_cast<int>(Tab::Count); ++i) {
        bool active = (static_cast<int>(tab_) == i);
        std::string label = kTabNames[i];
        int tw = 150;
        SDL_Rect trect{tx, 20, tw, 48};
        if (active) {
            SDL_SetRenderDrawColor(renderer_, 255, 144, 0, 255);
            SDL_Rect underline{tx + 12, 82, tw - 24, 5};
            SDL_RenderFillRect(renderer_, &underline);
        }
        draw_text_centered(active ? font_bold_ : font_regular_, label, trect,
                           active ? SDL_Color{255, 144, 0, 255} : SDL_Color{200, 200, 200, 255});
        tx += tw + 8;
    }

    // Right-side status (Page / Search / Category)
    std::string right_info;
    if (tab_ == Tab::Search && !search_query_.empty()) {
        right_info = "\"" + search_query_ + "\"  |  Page " + std::to_string(page_);
    } else if (tab_ == Tab::Categories && in_category_feed_) {
        right_info = active_category_.name + "  |  Page " + std::to_string(page_);
    } else if (tab_ != Tab::Categories && tab_ != Tab::Favorites && tab_ != Tab::History) {
        right_info = "Page " + std::to_string(page_);
    }
    if (!right_info.empty()) {
        SDL_Rect rbox{kWidth - 460, 22, 424, 44};
        draw_text_centered(font_small_, right_info, rbox, SDL_Color{180, 180, 180, 255});
    }
}

void App::render_categories_grid() {
    const auto& cats = pornhub::get_categories();
    constexpr int kCols = 4;
    int margin_x = 48;
    int start_y = 124;
    int gap = 22;
    int card_w = (kWidth - margin_x * 2 - gap * (kCols - 1)) / kCols;
    int card_h = 112;

    for (int i = 0; i < static_cast<int>(cats.size()); ++i) {
        int r = i / kCols;
        int c = i % kCols;
        int x = margin_x + c * (card_w + gap);
        int y = start_y + r * (card_h + gap);
        if (y + card_h > kHeight - 56) break;

        bool sel = (i == selected_cat_idx_);
        SDL_Rect box{x, y, card_w, card_h};
        SDL_SetRenderDrawColor(renderer_, sel ? 255 : 28, sel ? 144 : 28, sel ? 0 : 28, 255);
        SDL_RenderFillRect(renderer_, &box);

        if (!sel) {
            SDL_SetRenderDrawColor(renderer_, 55, 55, 55, 255);
            SDL_RenderDrawRect(renderer_, &box);
        }

        draw_text_centered(font_bold_, cats[i].name, box,
                           sel ? SDL_Color{0, 0, 0, 255} : SDL_Color{240, 240, 240, 255});
    }
}

void App::render_browse_grid() {
    if (feed_loading_ || items_.empty()) {
        SDL_Rect center{0, 120, kWidth, kHeight - 200};
        draw_text_centered(font_bold_,
                           feed_status_.empty() ? "No videos found." : feed_status_,
                           center, SDL_Color{180, 180, 180, 255});
        return;
    }

    constexpr int kCols = 4;
    constexpr int kRowsVisible = 3;
    int card_w = 384;
    int thumb_h = 216; // Exact 16:9
    int card_h = thumb_h + 72; // 288px total: 3 rows fit cleanly above pagination & footer
    int gap_x = 24;
    int gap_y = 13;
    int margin_x = (kWidth - (kCols * card_w + (kCols - 1) * gap_x)) / 2;
    int start_y = 100;

    int first_idx = scroll_row_ * kCols;
    int max_visible = kCols * kRowsVisible; // 12 cards (3 rows x 4 cols)

    // Prioritize visible thumbnails (plus 1 row prefetch) whenever scroll_row_ or feed changes
    if (last_priority_row_ != scroll_row_) {
        last_priority_row_ = scroll_row_;
        std::vector<std::string> prio;
        prio.reserve(max_visible + kCols);
        int prefetch_end = std::min(static_cast<int>(items_.size()), first_idx + max_visible + kCols);
        for (int i = first_idx; i < prefetch_end; ++i) {
            if (!items_[i].thumb_url.empty()) {
                prio.push_back(items_[i].thumb_url);
            }
        }
        thumbs_.set_visible_urls(prio);
    }

    for (int vis = 0; vis < max_visible; ++vis) {
        int idx = first_idx + vis;
        if (idx >= static_cast<int>(items_.size())) break;

        int r = vis / kCols;
        int c = vis % kCols;
        int x = margin_x + c * (card_w + gap_x);
        int y = start_y + r * (card_h + gap_y);
        bool sel = (pagination_focus_ == 0 && idx == selected_idx_);

        const auto& item = items_[idx];

        // Card container
        SDL_Rect card{x, y, card_w, card_h};
        SDL_SetRenderDrawColor(renderer_, sel ? 34 : 22, sel ? 34 : 22, sel ? 34 : 22, 255);
        SDL_RenderFillRect(renderer_, &card);

        // Thumbnail area
        SDL_Rect trect{x, y, card_w, thumb_h};
        SDL_Texture* tex = thumbs_.get(renderer_, item.thumb_url);
        if (tex) {
            SDL_RenderCopy(renderer_, tex, nullptr, &trect);
        } else {
            SDL_SetRenderDrawColor(renderer_, 36, 36, 36, 255);
            SDL_RenderFillRect(renderer_, &trect);
            draw_text_centered(font_small_, "Loading...", trect, SDL_Color{100, 100, 100, 255});
        }

        // Duration pill
        if (!item.duration.empty()) {
            SDL_Rect dur_bg{x + card_w - 84, y + thumb_h - 30, 76, 24};
            SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
            SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 200);
            SDL_RenderFillRect(renderer_, &dur_bg);
            draw_text_centered(font_small_, item.duration, dur_bg, SDL_Color{255, 255, 255, 255});
        }

        // Favorite badge
        if (store_.is_favorite(item.vkey)) {
            SDL_Rect fav_bg{x + 8, y + 8, 46, 24};
            SDL_SetRenderDrawColor(renderer_, 255, 144, 0, 230);
            SDL_RenderFillRect(renderer_, &fav_bg);
            draw_text_centered(font_small_, "FAV", fav_bg, SDL_Color{0, 0, 0, 255});
        }

        // Title (clipped to 2 lines so it never overlaps views)
        std::string short_title = item.title;
        if (short_title.size() > 54) short_title = short_title.substr(0, 51) + "...";
        SDL_Rect title_clip{x + 10, y + thumb_h + 4, card_w - 20, 44};
        SDL_RenderSetClipRect(renderer_, &title_clip);
        draw_text(font_small_, short_title, x + 10, y + thumb_h + 4,
                  sel ? SDL_Color{255, 255, 255, 255} : SDL_Color{220, 220, 220, 255},
                  card_w - 20);
        SDL_RenderSetClipRect(renderer_, nullptr);

        // Meta line (views + rating)
        std::string meta;
        if (!item.views.empty()) meta += item.views + " views";
        if (!item.rating.empty()) {
            if (!meta.empty()) meta += "   |   ";
            meta += item.rating;
        }
        if (!meta.empty()) {
            draw_text(font_small_, meta, x + 10, y + card_h - 24, SDL_Color{150, 150, 150, 255});
        }

        // Focus orange border (4px thick)
        if (sel) {
            SDL_SetRenderDrawColor(renderer_, 255, 144, 0, 255);
            for (int b = 0; b < 4; ++b) {
                SDL_Rect border{x - b, y - b, card_w + 2 * b, card_h + 2 * b};
                SDL_RenderDrawRect(renderer_, &border);
            }
        }
    }

    // Bottom pagination & scroll indicator bar (y = 994..1028, cleanly above footer at 1032)
    int total_items = static_cast<int>(items_.size());
    int show_first = first_idx + 1;
    int show_last = std::min(total_items, first_idx + max_visible);

    if (is_paginated_tab()) {
        int bar_y = 994;
        int btn_w = 220;
        int btn_h = 34;

        // Prev Page button
        bool can_prev = (page_ > 1);
        bool prev_sel = (pagination_focus_ == 1);
        SDL_Rect prev_box{margin_x, bar_y, btn_w, btn_h};
        SDL_SetRenderDrawColor(renderer_,
                               prev_sel ? 255 : (can_prev ? 34 : 20),
                               prev_sel ? 144 : (can_prev ? 34 : 20),
                               prev_sel ? 0   : (can_prev ? 34 : 20), 255);
        SDL_RenderFillRect(renderer_, &prev_box);
        SDL_SetRenderDrawColor(renderer_, prev_sel ? 255 : 65, prev_sel ? 180 : 65, prev_sel ? 60 : 65, 255);
        SDL_RenderDrawRect(renderer_, &prev_box);
        draw_text_centered(font_small_, "[L2] < Prev Page", prev_box,
                           prev_sel ? SDL_Color{0, 0, 0, 255}
                                    : (can_prev ? SDL_Color{225, 225, 225, 255} : SDL_Color{90, 90, 90, 255}));

        // Center page & item range info
        std::string info = "Page " + std::to_string(page_) + "   |   Items " +
                           std::to_string(show_first) + "-" + std::to_string(show_last) +
                           " of " + std::to_string(total_items);
        SDL_Rect info_box{margin_x + btn_w + 16, bar_y,
                          kWidth - 2 * margin_x - 2 * btn_w - 32, btn_h};
        draw_text_centered(font_small_, info, info_box, SDL_Color{170, 170, 170, 255});

        // Next Page button
        bool next_sel = (pagination_focus_ == 2);
        SDL_Rect next_box{kWidth - margin_x - btn_w, bar_y, btn_w, btn_h};
        SDL_SetRenderDrawColor(renderer_,
                               next_sel ? 255 : 34,
                               next_sel ? 144 : 34,
                               next_sel ? 0   : 34, 255);
        SDL_RenderFillRect(renderer_, &next_box);
        SDL_SetRenderDrawColor(renderer_, next_sel ? 255 : 65, next_sel ? 180 : 65, next_sel ? 60 : 65, 255);
        SDL_RenderDrawRect(renderer_, &next_box);
        draw_text_centered(font_small_, "Next Page > [R2]", next_box,
                           next_sel ? SDL_Color{0, 0, 0, 255} : SDL_Color{225, 225, 225, 255});
    } else if (total_items > max_visible) {
        std::string info = "Items " + std::to_string(show_first) + "-" +
                           std::to_string(show_last) + " of " + std::to_string(total_items);
        SDL_Rect info_box{margin_x, 994, kWidth - 2 * margin_x, 34};
        draw_text_centered(font_small_, info, info_box, SDL_Color{170, 170, 170, 255});
    }
}

void App::render_footer() {
    SDL_Rect bar{0, kHeight - 48, kWidth, 48};
    SDL_SetRenderDrawColor(renderer_, 16, 16, 16, 255);
    SDL_RenderFillRect(renderer_, &bar);

    std::string hints =
        "[X / Enter] Play   [Square / F] Favorite   [Triangle / S] Search   "
        "[L1/R1] Tabs   [L2/R2 / PgUp/PgDn] Page   [O / Esc] Back";
    draw_text_centered(font_small_, hints, bar, SDL_Color{170, 170, 170, 255});
}

void App::render_player() {
    player_.render(renderer_, kWidth, kHeight);

    // Loading / Error overlay
    std::string center_msg;
    if (details_loading_) {
        center_msg = "Fetching stream for: " + current_video_item_.title;
    } else if (!player_error_.empty()) {
        center_msg = player_error_;
    } else {
        auto st = player_.state();
        if (st == HlsPlayer::State::Loading || st == HlsPlayer::State::Error || st == HlsPlayer::State::Ended) {
            center_msg = player_.status_text();
        }
    }

    if (!center_msg.empty()) {
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
        SDL_Rect pill{kWidth / 2 - 420, kHeight / 2 - 40, 840, 80};
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 200);
        SDL_RenderFillRect(renderer_, &pill);
        SDL_SetRenderDrawColor(renderer_, 255, 144, 0, 255);
        SDL_RenderDrawRect(renderer_, &pill);
        draw_text_centered(font_bold_, center_msg, pill, SDL_Color{255, 255, 255, 255});
    }

    // OSD overlay (auto-hide unless paused or loading)
    bool show_osd = (SDL_GetTicks() < osd_visible_until_) ||
                    player_.is_paused() || details_loading_ || !player_error_.empty();
    if (!show_osd) return;

    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

    // Top bar
    SDL_Rect top{0, 0, kWidth, 84};
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 190);
    SDL_RenderFillRect(renderer_, &top);

    std::string title = current_details_.title.empty() ? current_video_item_.title : current_details_.title;
    draw_text(font_bold_, title, 36, 24, SDL_Color{255, 255, 255, 255});

    // Quality badge
    if (!current_details_.qualities.empty()) {
        std::string qlabel = current_details_.qualities[quality_idx_].label;
        SDL_Rect qbox{kWidth - 150, 20, 110, 42};
        SDL_SetRenderDrawColor(renderer_, 255, 144, 0, 255);
        SDL_RenderFillRect(renderer_, &qbox);
        draw_text_centered(font_bold_, qlabel, qbox, SDL_Color{0, 0, 0, 255});
    }

    // VR Mode badge
    if (vr_mode_is_active(player_.vr().mode())) {
        std::string vrlabel = vr_mode_name(player_.vr().mode());
        SDL_Rect vbox{kWidth - 400, 20, 236, 42};
        SDL_SetRenderDrawColor(renderer_, 32, 140, 255, 230);
        SDL_RenderFillRect(renderer_, &vbox);
        draw_text_centered(font_bold_, vrlabel, vbox, SDL_Color{255, 255, 255, 255});
    }

    // Bottom bar with progress bar
    SDL_Rect bot{0, kHeight - 130, kWidth, 130};
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 200);
    SDL_RenderFillRect(renderer_, &bot);

    double cur = player_.display_time();
    double dur = player_.duration();
    double ratio = (dur > 0.0) ? std::clamp(cur / dur, 0.0, 1.0) : 0.0;

    SDL_Rect track{48, kHeight - 98, kWidth - 96, 14};
    SDL_SetRenderDrawColor(renderer_, 65, 65, 65, 255);
    SDL_RenderFillRect(renderer_, &track);

    SDL_Rect fill{track.x, track.y, static_cast<int>(track.w * ratio), track.h};
    SDL_SetRenderDrawColor(renderer_, 255, 144, 0, 255);
    SDL_RenderFillRect(renderer_, &fill);

    // Scrubber knob
    int knob_x = track.x + static_cast<int>(track.w * ratio) - 8;
    SDL_Rect knob{knob_x, track.y - 5, 16, 24};
    SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 255);
    SDL_RenderFillRect(renderer_, &knob);

    std::string time_str = format_time(cur) + " / " + format_time(dur);
    if (player_.is_scrubbing()) time_str += "   [SEEKING]";
    else if (player_.is_paused()) time_str += "   [PAUSED]";
    if (store_.is_favorite(current_video_item_.vkey)) time_str += "   [FAVORITED]";
    draw_text(font_regular_, time_str, 48, kHeight - 72, SDL_Color{240, 240, 240, 255});

    std::string p_hints = vr_mode_is_active(player_.vr().mode())
        ? "[R-Stick / Drag] Look   [R3 / V] VR Mode   [L3 / R] Recenter   [Touchpad / G] Gyro   [Triangle] Quality   [O] Back"
        : "[X] Play/Pause   [Left/Right] -/+15s   [Up/Down] Vol   [L1/R1] -/+60s   "
          "[R3 / V] VR Mode   [Triangle] Quality   [Square] Fav   [O] Back";
    SDL_Rect hbox{48, kHeight - 36, kWidth - 96, 28};
    draw_text_centered(font_small_, p_hints, hbox, SDL_Color{170, 170, 170, 255});

    // Floating toast notification (seek/volume/quality/fav)
    if (!toast_msg_.empty() && SDL_GetTicks() < toast_until_) {
        SDL_Rect tbox{kWidth / 2 - 180, 110, 360, 56};
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 210);
        SDL_RenderFillRect(renderer_, &tbox);
        SDL_SetRenderDrawColor(renderer_, 255, 144, 0, 255);
        SDL_RenderDrawRect(renderer_, &tbox);
        draw_text_centered(font_bold_, toast_msg_, tbox, SDL_Color{255, 255, 255, 255});
    }
}

void App::render() {
    if (screen_ == Screen::Player) {
        render_player();
    } else {
        SDL_SetRenderDrawColor(renderer_, 12, 12, 12, 255);
        SDL_RenderClear(renderer_);

        render_header();
        if (tab_ == Tab::Categories && !in_category_feed_) {
            render_categories_grid();
        } else {
            render_browse_grid();
        }
        render_footer();

        if (osk_.is_open()) {
            osk_.render(renderer_, font_regular_, font_bold_, kWidth, kHeight);
        }
    }

    SDL_RenderPresent(renderer_);
}
