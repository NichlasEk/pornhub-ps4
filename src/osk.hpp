#pragma once

#include <SDL.h>
#include <SDL_ttf.h>
#include <string>
#include <vector>

class OnScreenKeyboard {
public:
    OnScreenKeyboard();

    void open(const std::string& initial = "");
    void close();
    bool is_open() const { return open_; }
    const std::string& text() const { return text_; }

    enum class Result {
        None,
        Submitted,
        Cancelled
    };

    Result handle_nav(int dx, int dy, bool confirm, bool back, bool space, bool backspace, bool submit);
    Result handle_text_input(const char* utf8);
    Result handle_key(SDL_Keycode key);

    void render(SDL_Renderer* renderer, TTF_Font* font_regular, TTF_Font* font_bold, int win_w, int win_h);

private:
    bool open_ = false;
    std::string text_;
    int row_ = 1;
    int col_ = 0;
    std::vector<std::vector<std::string>> rows_;
};
