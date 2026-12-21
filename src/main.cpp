#include "app.hpp"
#include "http_client.hpp"
#include "platform.hpp"

#include <SDL.h>
#include <SDL_image.h>
#include <SDL_ttf.h>
#include <cstdio>
#include <fstream>

int main(int argc, char* argv[]) {
    platform::init_platform();
    platform::pin_current_thread(0); // Core 0: UI + Piglet GPU render
    http::global_init();

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        http::global_cleanup();
        platform::shutdown_platform();
        return 1;
    }

    if ((IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG | IMG_INIT_WEBP) & IMG_INIT_JPG) == 0) {
        std::fprintf(stderr, "IMG_Init warning: %s\n", IMG_GetError());
    }

    if (TTF_Init() != 0) {
        std::fprintf(stderr, "TTF_Init failed: %s\n", TTF_GetError());
        SDL_Quit();
        http::global_cleanup();
        platform::shutdown_platform();
        return 1;
    }

#ifdef __PS4__
    int win_w = 1920;
    int win_h = 1080;
    Uint32 win_flags = SDL_WINDOW_FULLSCREEN;
#else
    int win_w = 1280;
    int win_h = 720;
    Uint32 win_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_SHOWN;
#endif

    SDL_Window* window = SDL_CreateWindow("Pornhub PS4",
                                          SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          win_w, win_h, win_flags);
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        TTF_Quit();
        IMG_Quit();
        SDL_Quit();
        http::global_cleanup();
        platform::shutdown_platform();
        return 1;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_Renderer* renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer) {
        std::fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        TTF_Quit();
        IMG_Quit();
        SDL_Quit();
        http::global_cleanup();
        platform::shutdown_platform();
        return 1;
    }

    {
        SDL_RendererInfo rinfo{};
        SDL_GetRendererInfo(renderer, &rinfo);
        std::ofstream lf(platform::data_dir() + "/player.log", std::ios::app);
        if (lf.is_open()) {
            lf << "=== startup: renderer=" << (rinfo.name ? rinfo.name : "null")
               << " flags=0x" << std::hex << rinfo.flags << std::dec << "\n";
        }
    }

    // Open first connected DualShock 4 / GameController
    SDL_GameController* pad = nullptr;
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (SDL_IsGameController(i)) {
            pad = SDL_GameControllerOpen(i);
            if (pad) {
                if (SDL_GameControllerHasSensor(pad, SDL_SENSOR_GYRO)) {
                    SDL_GameControllerSetSensorEnabled(pad, SDL_SENSOR_GYRO, SDL_TRUE);
                }
                break;
            }
        }
    }

    SDL_StartTextInput();

    {
        App app;
        if (app.init(renderer)) {
            while (!app.should_quit()) {
                SDL_Event ev;
                while (SDL_PollEvent(&ev)) {
                    if (ev.type == SDL_CONTROLLERDEVICEADDED && !pad) {
                        if (SDL_IsGameController(ev.cdevice.which)) {
                            pad = SDL_GameControllerOpen(ev.cdevice.which);
                            if (pad && SDL_GameControllerHasSensor(pad, SDL_SENSOR_GYRO)) {
                                SDL_GameControllerSetSensorEnabled(pad, SDL_SENSOR_GYRO, SDL_TRUE);
                            }
                        }
                    } else if (ev.type == SDL_CONTROLLERDEVICEREMOVED && pad) {
                        if (SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad)) == ev.cdevice.which) {
                            SDL_GameControllerClose(pad);
                            pad = nullptr;
                        }
                    }
                    app.handle_event(ev);
                }

                app.update();
                app.render();
            }
        }
        app.shutdown();
    }

    SDL_StopTextInput();
    if (pad) SDL_GameControllerClose(pad);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    TTF_Quit();
    IMG_Quit();
    SDL_Quit();
    http::global_cleanup();
    platform::shutdown_platform();
    return 0;
}
