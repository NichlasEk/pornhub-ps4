#include "osk.hpp"

#include <algorithm>

OnScreenKeyboard::OnScreenKeyboard() {
    rows_ = {
        {"1","2","3","4","5","6","7","8","9","0"},
        {"q","w","e","r","t","y","u","i","o","p"},
        {"a","s","d","f","g","h","j","k","l","-"},
        {"z","x","c","v","b","n","m","_","DEL","CLR"},
        {"SPACE","SEARCH","CANCEL"}
    };
}

void OnScreenKeyboard::open(const std::string& initial) {
    open_ = true;
    text_ = initial;
    row_ = 1;
    col_ = 0;
}

void OnScreenKeyboard::close() {
    open_ = false;
}

OnScreenKeyboard::Result OnScreenKeyboard::handle_nav(int dx, int dy, bool confirm, bool back,
                                                      bool space, bool backspace, bool submit) {
    if (!open_) return Result::None;

    if (back) {
        close();
        return Result::Cancelled;
    }
    if (submit && !text_.empty()) {
        close();
        return Result::Submitted;
    }
    if (backspace && !text_.empty()) {
        text_.pop_back();
    }
    if (space) {
        if (text_.size() < 64) text_.push_back(' ');
    }

    if (dy != 0) {
        row_ = (row_ + dy + static_cast<int>(rows_.size())) % static_cast<int>(rows_.size());
        col_ = std::min(col_, static_cast<int>(rows_[row_].size()) - 1);
    }
    if (dx != 0) {
        int n = static_cast<int>(rows_[row_].size());
        col_ = (col_ + dx + n) % n;
    }

    if (confirm) {
        const std::string& key = rows_[row_][col_];
        if (key == "DEL") {
            if (!text_.empty()) text_.pop_back();
        } else if (key == "CLR") {
            text_.clear();
        } else if (key == "SPACE") {
            if (text_.size() < 64) text_.push_back(' ');
        } else if (key == "SEARCH") {
            if (!text_.empty()) {
                close();
                return Result::Submitted;
            }
        } else if (key == "CANCEL") {
            close();
            return Result::Cancelled;
        } else {
            if (text_.size() < 64) text_ += key;
        }
    }

    return Result::None;
}

OnScreenKeyboard::Result OnScreenKeyboard::handle_text_input(const char* utf8) {
    if (!open_ || !utf8) return Result::None;
    if (text_.size() < 64) {
        text_ += utf8;
    }
    return Result::None;
}

OnScreenKeyboard::Result OnScreenKeyboard::handle_key(SDL_Keycode key) {
    if (!open_) return Result::None;
    switch (key) {
        case SDLK_BACKSPACE:
            if (!text_.empty()) text_.pop_back();
            return Result::None;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            if (!text_.empty()) {
                close();
                return Result::Submitted;
            }
            return Result::None;
        case SDLK_ESCAPE:
            close();
            return Result::Cancelled;
        case SDLK_UP:    return handle_nav(0, -1, false, false, false, false, false);
        case SDLK_DOWN:  return handle_nav(0,  1, false, false, false, false, false);
        case SDLK_LEFT:  return handle_nav(-1, 0, false, false, false, false, false);
        case SDLK_RIGHT: return handle_nav( 1, 0, false, false, false, false, false);
        default:
            return Result::None;
    }
}

static void draw_centered_text(SDL_Renderer* r, TTF_Font* font, const std::string& s,
                               SDL_Color col, const SDL_Rect& box) {
    if (s.empty() || !font) return;
    SDL_Surface* surf = TTF_RenderUTF8_Blended(font, s.c_str(), col);
    if (!surf) return;
    SDL_Texture* tex = SDL_CreateTextureFromSurface(r, surf);
    if (tex) {
        SDL_Rect dst{
            box.x + (box.w - surf->w) / 2,
            box.y + (box.h - surf->h) / 2,
            surf->w, surf->h
        };
        SDL_RenderCopy(r, tex, nullptr, &dst);
        SDL_DestroyTexture(tex);
    }
    SDL_FreeSurface(surf);
}

void OnScreenKeyboard::render(SDL_Renderer* renderer, TTF_Font* font_regular, TTF_Font* font_bold,
                              int win_w, int win_h) {
    if (!open_) return;

    // Dim backdrop
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 210);
    SDL_Rect full{0, 0, win_w, win_h};
    SDL_RenderFillRect(renderer, &full);

    int panel_w = std::min(win_w - 120, 960);
    int panel_h = 460;
    int px = (win_w - panel_w) / 2;
    int py = (win_h - panel_h) / 2;

    // Panel background
    SDL_SetRenderDrawColor(renderer, 24, 24, 24, 255);
    SDL_Rect panel{px, py, panel_w, panel_h};
    SDL_RenderFillRect(renderer, &panel);
    SDL_SetRenderDrawColor(renderer, 255, 144, 0, 255);
    SDL_RenderDrawRect(renderer, &panel);

    // Search input box
    SDL_Rect input_box{px + 24, py + 24, panel_w - 48, 56};
    SDL_SetRenderDrawColor(renderer, 12, 12, 12, 255);
    SDL_RenderFillRect(renderer, &input_box);
    SDL_SetRenderDrawColor(renderer, 90, 90, 90, 255);
    SDL_RenderDrawRect(renderer, &input_box);

    std::string display = text_.empty() ? "Type to search Pornhub..." : (text_ + "_");
    SDL_Color txt_col = text_.empty() ? SDL_Color{130, 130, 130, 255} : SDL_Color{255, 255, 255, 255};
    if (font_bold) {
        SDL_Surface* surf = TTF_RenderUTF8_Blended(font_bold, display.c_str(), txt_col);
        if (surf) {
            SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer, surf);
            if (tex) {
                SDL_Rect dst{input_box.x + 16, input_box.y + (input_box.h - surf->h) / 2, surf->w, surf->h};
                if (dst.w > input_box.w - 32) dst.w = input_box.w - 32;
                SDL_RenderCopy(renderer, tex, nullptr, &dst);
                SDL_DestroyTexture(tex);
            }
            SDL_FreeSurface(surf);
        }
    }

    // Keys
    int start_y = py + 100;
    int row_h = 58;
    int gap = 8;

    for (int r = 0; r < static_cast<int>(rows_.size()); ++r) {
        int n = static_cast<int>(rows_[r].size());
        int total_w = panel_w - 48;
        int key_w = (total_w - (n - 1) * gap) / n;
        int y = start_y + r * (row_h + gap);

        for (int c = 0; c < n; ++c) {
            int x = px + 24 + c * (key_w + gap);
            SDL_Rect krect{x, y, key_w, row_h};
            bool focused = (r == row_ && c == col_);

            if (focused) {
                SDL_SetRenderDrawColor(renderer, 255, 144, 0, 255);
            } else if (rows_[r][c] == "SEARCH") {
                SDL_SetRenderDrawColor(renderer, 180, 100, 0, 255);
            } else {
                SDL_SetRenderDrawColor(renderer, 42, 42, 42, 255);
            }
            SDL_RenderFillRect(renderer, &krect);

            SDL_Color kcol = focused ? SDL_Color{0, 0, 0, 255} : SDL_Color{240, 240, 240, 255};
            draw_centered_text(renderer, focused ? font_bold : font_regular, rows_[r][c], kcol, krect);
        }
    }

    // Hint bar
    SDL_Rect hint{px, py + panel_h - 32, panel_w, 26};
    draw_centered_text(renderer, font_regular,
                       "[X] Select   [Square] Backspace   [Triangle] Space   [Options] Search   [O] Cancel",
                       SDL_Color{170, 170, 170, 255}, hint);
}
