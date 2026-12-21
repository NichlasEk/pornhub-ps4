#pragma once

// PSVR Hardware Interface Scaffold (Phase 3: Real PSVR1 CUH-ZVR1/ZVR2 Hardware)
//
// Notes for hardware bring-up on jailbroken PS4:
// - param.sfo ATTRIBUTE bit 14 (0x4000 = 16384) is enabled in Makefile so Orbis OS
//   marks this PKG as "PSVR Supported" (hybrid app: launches normally without HMD).
// - OpenOrbis provides stub libraries:
//     -lSceHmd -lSceHmdDistortion -lSceHmdSetupDialog -lSceVrTracker
// - Once a PSVR headset is connected for testing, implement `PsvrHmd::init()` and
//   `PsvrHmd::poll_pose()` using either:
//     1) Sony's libSceHmd (`sceHmdInitialize` / `sceHmdOpen` / `sceHmdReprojection*`)
//        + `libSceVrTracker` for 3DOF/6DOF pose, OR
//     2) Direct PSVR Processor Unit USB HID (VID 0x054C, PID 0x09AF, interface 4/5)
//        to switch Cinematic -> VR mode and read 1000Hz IMU gyro/accel packets.

#include <cstdint>

struct PsvrPose {
    float yaw = 0.0f;   // radians
    float pitch = 0.0f; // radians
    float roll = 0.0f;  // radians
    bool valid = false;
};

class PsvrHmd {
public:
    bool init() {
        // TODO(Phase 3): probe libSceHmd / PSVR Processor Unit when hardware is available
        connected_ = false;
        return false;
    }

    void shutdown() {
        connected_ = false;
    }

    bool is_connected() const { return connected_; }

    PsvrPose poll_pose() const {
        return PsvrPose{};
    }

private:
    bool connected_ = false;
};
