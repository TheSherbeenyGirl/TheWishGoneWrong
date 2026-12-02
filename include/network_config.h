#pragma once

#include <algorithm>
#include <cstdlib>
#include <string>

namespace network_config {
inline int port(const char* name, int fallback) {
    const char* value = std::getenv(name);
    if (!value || !*value) return fallback;
    char* end = nullptr;
    const long parsed = std::strtol(value, &end, 10);
    if (!end || *end != '\0' || parsed < 1 || parsed > 65535) {
        return fallback;
    }
    return static_cast<int>(parsed);
}

inline const int discoveryPort = port("TWGW_DISCOVERY_PORT", 5010);
inline const int cameraPort = port("TWGW_CAMERA_PORT", 5006);
inline const int handsPort = port("TWGW_HANDS_PORT", 5005);
inline const int markerPort = port("TWGW_MARKER_PORT", 5007);
inline const int occlusionPort = port("TWGW_OCCLUSION_PORT", 5008);
}
