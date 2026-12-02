"""Python-side port defaults; keep these aligned with include/network_config.h."""
import os


def port(name: str, default: int) -> int:
    value = int(os.environ.get(name, default))
    if not 1 <= value <= 65535:
        raise ValueError(f"{name} must be between 1 and 65535")
    return value


DISCOVERY_PORT = port("TWGW_DISCOVERY_PORT", 5010)
CAMERA_TCP_PORT = port("TWGW_CAMERA_PORT", 5006)
HANDS_UDP_PORT = port("TWGW_HANDS_PORT", 5005)
AR_UDP_PORT = port("TWGW_MARKER_PORT", 5007)
OCCLUSION_TCP_PORT = port("TWGW_OCCLUSION_PORT", 5008)
PHONE_CAMERA_PORT = port("TWGW_PHONE_CAMERA_PORT", 8080)
