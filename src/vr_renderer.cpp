#include "vr_renderer.hpp"

#include <algorithm>
#include <cmath>

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kHalfPi = kPi * 0.5f;
constexpr float kTwoPi = kPi * 2.0f;
constexpr float kDegToRad = kPi / 180.0f;

// PSVR1 (CUH-ZVR1/ZVR2) radial barrel distortion approximation
constexpr float kPsvrK1 = 0.22f;
constexpr float kPsvrK2 = 0.14f;
constexpr float kPsvrIpdOffset = 0.025f;
} // namespace

const char* vr_mode_name(VrMode mode) {
    switch (mode) {
        case VrMode::Off:          return "Flat 2D";
        case VrMode::Vr180_2D:     return "VR 180 SBS Pan";
        case VrMode::Vr180_PSVR:   return "PSVR 180 SBS";
        case VrMode::Vr180TB_2D:   return "VR 180 TB Pan";
        case VrMode::Vr180TB_PSVR: return "PSVR 180 TB";
        case VrMode::Vr360_2D:     return "VR 360 Pan";
        case VrMode::Vr360_PSVR:   return "PSVR 360 Stereo";
        default:                   return "Flat 2D";
    }
}

bool vr_mode_is_stereo(VrMode mode) {
    return mode == VrMode::Vr180_PSVR || mode == VrMode::Vr180TB_PSVR || mode == VrMode::Vr360_PSVR;
}

bool vr_mode_is_active(VrMode mode) {
    return mode != VrMode::Off;
}

VrRenderer::VrRenderer() {
    verts_.reserve(2048);
    indices_.reserve(8192);
}

void VrRenderer::set_mode(VrMode mode) {
    mode_ = mode;
    recenter();
}

void VrRenderer::cycle_mode() {
    int next = (static_cast<int>(mode_) + 1) % static_cast<int>(VrMode::Count);
    set_mode(static_cast<VrMode>(next));
}

void VrRenderer::add_look_delta(float dyaw_rad, float dpitch_rad) {
    yaw_ += dyaw_rad;
    pitch_ += dpitch_rad;

    // Clamp pitch to avoid gimbal flip
    constexpr float kMaxPitch = 1.38f; // ~79 deg
    pitch_ = std::clamp(pitch_, -kMaxPitch, kMaxPitch);

    // For 180° modes, clamp yaw to hemisphere edges; for 360° wrap smoothly
    bool is_180 = (mode_ == VrMode::Vr180_2D || mode_ == VrMode::Vr180_PSVR ||
                   mode_ == VrMode::Vr180TB_2D || mode_ == VrMode::Vr180TB_PSVR);
    if (is_180) {
        yaw_ = std::clamp(yaw_, -kHalfPi, kHalfPi);
    } else {
        while (yaw_ > kPi) yaw_ -= kTwoPi;
        while (yaw_ < -kPi) yaw_ += kTwoPi;
    }
}

void VrRenderer::set_orientation(float yaw_rad, float pitch_rad, float roll_rad) {
    yaw_ = yaw_rad;
    pitch_ = std::clamp(pitch_rad, -1.38f, 1.38f);
    roll_ = roll_rad;
}

void VrRenderer::recenter() {
    yaw_ = 0.0f;
    pitch_ = 0.0f;
    roll_ = 0.0f;
}

void VrRenderer::adjust_fov(float delta_deg) {
    fov_deg_ = std::clamp(fov_deg_ + delta_deg, 60.0f, 125.0f);
}

bool VrRenderer::render(SDL_Renderer* renderer, SDL_Texture* tex, int win_w, int win_h) {
    if (mode_ == VrMode::Off || !renderer || !tex || win_w <= 0 || win_h <= 0) {
        return false;
    }

    bool is_180 = (mode_ == VrMode::Vr180_2D || mode_ == VrMode::Vr180_PSVR ||
                   mode_ == VrMode::Vr180TB_2D || mode_ == VrMode::Vr180TB_PSVR);
    bool stereo = vr_mode_is_stereo(mode_);

    StereoLayout layout = StereoLayout::Mono;
    if (mode_ == VrMode::Vr180_2D || mode_ == VrMode::Vr180_PSVR) {
        layout = StereoLayout::SideBySide;
    } else if (mode_ == VrMode::Vr180TB_2D || mode_ == VrMode::Vr180TB_PSVR) {
        layout = StereoLayout::TopBottom;
    }

    if (!stereo) {
        // 2D Magic-Window mode: render left eye (or full 360) across full screen
        render_eye(renderer, tex, 0, 0, win_w, win_h, 0, is_180, layout, false);
    } else {
        // PSVR Stereo SBS mode: two side-by-side eye viewports with barrel distortion
        int half_w = win_w / 2;
        render_eye(renderer, tex, 0, 0, half_w, win_h, 0, is_180, layout, true);
        render_eye(renderer, tex, half_w, 0, win_w - half_w, win_h, 1, is_180, layout, true);
    }

    return true;
}

void VrRenderer::render_eye(SDL_Renderer* renderer, SDL_Texture* tex,
                            int vp_x, int vp_y, int vp_w, int vp_h,
                            int eye_idx, bool is_180, StereoLayout layout, bool barrel_distort) {
    const int cols = barrel_distort ? 28 : 32;
    const int rows = barrel_distort ? 28 : 20;
    const int stride = cols + 1;

    verts_.clear();
    indices_.clear();
    verts_.resize(static_cast<size_t>((cols + 1) * (rows + 1)));

    const float aspect = static_cast<float>(vp_w) / static_cast<float>(vp_h);
    const float effective_fov = barrel_distort ? std::max(fov_deg_, 96.0f) : fov_deg_;
    const float tan_half_vfov = std::tan(effective_fov * 0.5f * kDegToRad);

    // Precompute camera rotation trig
    const float cy = std::cos(yaw_),   sy = std::sin(yaw_);
    const float cp = std::cos(pitch_), sp = std::sin(pitch_);
    const float cr = std::cos(roll_),  sr = std::sin(roll_);

    const float cx = barrel_distort ? (eye_idx == 0 ? kPsvrIpdOffset : -kPsvrIpdOffset) : 0.0f;

    for (int r = 0; r <= rows; ++r) {
        float ty = static_cast<float>(r) / static_cast<float>(rows);
        float ny = ty * 2.0f - 1.0f; // -1 (top) to +1 (bottom)
        float sy_px = static_cast<float>(vp_y) + ty * static_cast<float>(vp_h);

        for (int c = 0; c <= cols; ++c) {
            float tx = static_cast<float>(c) / static_cast<float>(cols);
            float nx = tx * 2.0f - 1.0f; // -1 (left) to +1 (right)
            float sx_px = static_cast<float>(vp_x) + tx * static_cast<float>(vp_w);

            float lx = (nx - cx) * aspect;
            float ly = ny;

            float shade = 1.0f;
            float ux = lx * tan_half_vfov;
            float uy = -ly * tan_half_vfov; // +Y is up in 3D space

            if (barrel_distort) {
                float r2 = lx * lx + ly * ly;
                float dist = 1.0f + kPsvrK1 * r2 + kPsvrK2 * r2 * r2;
                ux = lx * dist * tan_half_vfov;
                uy = -ly * dist * tan_half_vfov;

                // Smooth circular PSVR lens mask
                float rad = std::sqrt(r2);
                if (rad > 0.92f) {
                    shade = std::clamp((1.05f - rad) / 0.13f, 0.0f, 1.0f);
                }
            }

            // Normalize local ray
            float inv_len = 1.0f / std::sqrt(ux * ux + uy * uy + 1.0f);
            float rx = ux * inv_len;
            float ry = uy * inv_len;
            float rz = inv_len;

            // Apply roll (Z), then pitch (X), then yaw (Y)
            float x1 = rx * cr - ry * sr;
            float y1 = rx * sr + ry * cr;
            float z1 = rz;

            float x2 = x1;
            float y2 = y1 * cp + z1 * sp;
            float z2 = -y1 * sp + z1 * cp;

            float dx = x2 * cy + z2 * sy;
            float dy = y2;
            float dz = -x2 * sy + z2 * cy;

            // Convert 3D ray to spherical coordinates
            float lon = std::atan2(dx, dz); // [-pi, +pi]
            float lat = std::asin(std::clamp(dy, -1.0f, 1.0f)); // [-pi/2, +pi/2]

            float u = 0.5f;
            float v = 0.5f - (lat / kPi);
            v = std::clamp(v, 0.001f, 0.999f);

            if (is_180) {
                float u_eye = (lon / kPi) + 0.5f; // [-pi/2..+pi/2] -> [0..1]
                if (u_eye < 0.0f || u_eye > 1.0f) {
                    // Fade cleanly behind the 180° hemisphere
                    float over = (u_eye < 0.0f) ? -u_eye : (u_eye - 1.0f);
                    shade *= std::clamp(1.0f - over * 18.0f, 0.0f, 1.0f);
                    u_eye = std::clamp(u_eye, 0.001f, 0.999f);
                }
                if (layout == StereoLayout::SideBySide) {
                    u = (eye_idx == 0) ? (u_eye * 0.5f) : (0.5f + u_eye * 0.5f);
                } else if (layout == StereoLayout::TopBottom) {
                    u = u_eye;
                    v = (eye_idx == 0) ? (v * 0.5f) : (0.5f + v * 0.5f);
                } else {
                    u = u_eye;
                }
            } else {
                // 360° Equirectangular
                u = (lon / kTwoPi) + 0.5f;
                u = std::clamp(u, 0.0f, 1.0f);
            }

            Uint8 col = static_cast<Uint8>(std::clamp(shade * 255.0f, 0.0f, 255.0f));
            SDL_Vertex& vtx = verts_[static_cast<size_t>(r * stride + c)];
            vtx.position.x = sx_px;
            vtx.position.y = sy_px;
            vtx.tex_coord.x = u;
            vtx.tex_coord.y = v;
            vtx.color = SDL_Color{col, col, col, 255};
        }
    }

    // Build triangle indices, handling the 360° ±pi wrap seam cleanly
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            int i00 = r * stride + c;
            int i10 = i00 + 1;
            int i01 = i00 + stride;
            int i11 = i01 + 1;

            if (!is_180) {
                float u00 = verts_[static_cast<size_t>(i00)].tex_coord.x;
                float u10 = verts_[static_cast<size_t>(i10)].tex_coord.x;
                float u01 = verts_[static_cast<size_t>(i01)].tex_coord.x;
                float u11 = verts_[static_cast<size_t>(i11)].tex_coord.x;
                float umin = std::min({u00, u10, u01, u11});
                float umax = std::max({u00, u10, u01, u11});
                if (umax - umin > 0.5f) {
                    // Quad straddles the 360° seam: duplicate quad vertices and snap crossing side
                    int base = static_cast<int>(verts_.size());
                    SDL_Vertex q[4] = {
                        verts_[static_cast<size_t>(i00)],
                        verts_[static_cast<size_t>(i10)],
                        verts_[static_cast<size_t>(i01)],
                        verts_[static_cast<size_t>(i11)]
                    };
                    for (int k = 0; k < 4; ++k) {
                        if (q[k].tex_coord.x < 0.5f) q[k].tex_coord.x = 1.0f;
                        verts_.push_back(q[k]);
                    }
                    indices_.push_back(base + 0);
                    indices_.push_back(base + 1);
                    indices_.push_back(base + 2);
                    indices_.push_back(base + 1);
                    indices_.push_back(base + 3);
                    indices_.push_back(base + 2);
                    continue;
                }
            }

            indices_.push_back(i00);
            indices_.push_back(i10);
            indices_.push_back(i01);
            indices_.push_back(i10);
            indices_.push_back(i11);
            indices_.push_back(i01);
        }
    }

    SDL_RenderGeometry(renderer, tex,
                       verts_.data(), static_cast<int>(verts_.size()),
                       indices_.data(), static_cast<int>(indices_.size()));
}
