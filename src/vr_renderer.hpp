#pragma once

#include <SDL.h>
#include <vector>

enum class VrMode {
    Off = 0,
    Vr180_2D,     // 180° SBS video -> single 2D magic-window viewport (pan with stick/mouse)
    Vr180_PSVR,   // 180° SBS video -> dual stereo 960x1080 + PSVR barrel distortion
    Vr180TB_2D,   // 180° Top-Bottom video -> single 2D magic-window viewport
    Vr180TB_PSVR, // 180° Top-Bottom video -> dual stereo 960x1080 + PSVR barrel distortion
    Vr360_2D,     // 360° Equirectangular -> single 2D magic-window viewport
    Vr360_PSVR,   // 360° Equirectangular -> dual stereo + PSVR barrel distortion
    Count
};

const char* vr_mode_name(VrMode mode);
bool vr_mode_is_stereo(VrMode mode);
bool vr_mode_is_active(VrMode mode);

class VrRenderer {
public:
    VrRenderer();

    void set_mode(VrMode mode);
    VrMode mode() const { return mode_; }
    void cycle_mode();

    // Camera orientation in radians
    void add_look_delta(float dyaw_rad, float dpitch_rad);
    void set_orientation(float yaw_rad, float pitch_rad, float roll_rad = 0.0f);
    void recenter();

    float yaw() const { return yaw_; }
    float pitch() const { return pitch_; }
    float roll() const { return roll_; }

    void adjust_fov(float delta_deg);
    float fov_deg() const { return fov_deg_; }

    // Renders `tex` using the current VR projection into (0, 0, win_w, win_h).
    // Returns true if rendered in VR mode, false if mode == VrMode::Off.
    bool render(SDL_Renderer* renderer, SDL_Texture* tex, int win_w, int win_h);

private:
    enum class StereoLayout {
        Mono,
        SideBySide,
        TopBottom
    };

    void render_eye(SDL_Renderer* renderer, SDL_Texture* tex,
                    int vp_x, int vp_y, int vp_w, int vp_h,
                    int eye_idx, bool is_180, StereoLayout layout, bool barrel_distort);

    VrMode mode_ = VrMode::Off;
    float yaw_ = 0.0f;
    float pitch_ = 0.0f;
    float roll_ = 0.0f;
    float fov_deg_ = 96.0f;

    // Reusable buffers to avoid per-frame allocations
    std::vector<SDL_Vertex> verts_;
    std::vector<int> indices_;
};
