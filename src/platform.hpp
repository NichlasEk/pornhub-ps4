#pragma once

#include <string>
#include <sys/stat.h>

#ifdef __PS4__
#include <orbis/libkernel.h>
#include <orbis/Sysmodule.h>
#include <orbis/Net.h>
#include <orbis/NetCtl.h>
#endif

namespace platform {

inline std::string assets_dir() {
#ifdef __PS4__
    return "/app0/assets";
#else
    return "assets";
#endif
}

inline std::string data_dir() {
#ifdef __PS4__
    return "/data/pornhub_ps4";
#else
    return "data";
#endif
}

inline void ensure_data_dir() {
    std::string d = data_dir();
    mkdir(d.c_str(), 0777);
}

inline bool init_platform() {
    ensure_data_dir();
#ifdef __PS4__
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NETCTL);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_HTTP);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SSL);
    sceNetInit();
    sceNetCtlInit();
#endif
    return true;
}

inline void shutdown_platform() {
#ifdef __PS4__
    sceNetCtlTerm();
    sceNetTerm();
#endif
}

} // namespace platform
