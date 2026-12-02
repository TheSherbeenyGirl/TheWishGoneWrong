"""Phone stream discovery and shared frame-size settings."""

from concurrent.futures import ThreadPoolExecutor, as_completed, TimeoutError
import fcntl
import ipaddress
import os
import socket
import struct
import urllib.request

from network_config import PHONE_CAMERA_PORT

PHONE_STREAM_URL = os.environ.get("TWGW_PHONE_STREAM_URL")
FRAME_WIDTH = 960
FRAME_HEIGHT = 540


def _local_ipv4_networks():
    """Return the active IPv4 subnets on this Ubuntu host."""
    result = set()
    control = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        for _, name in socket.if_nameindex():
            request = struct.pack("256s", name.encode()[:15])
            try:
                address = socket.inet_ntoa(fcntl.ioctl(control, 0x8915, request)[20:24])
                netmask = socket.inet_ntoa(fcntl.ioctl(control, 0x891B, request)[20:24])
                network = ipaddress.IPv4Network(f"{address}/{netmask}", strict=False)
                if not address.startswith("127.") and network.num_addresses > 2:
                    # Avoid an unbounded scan on unusually large corporate LANs.
                    if network.num_addresses > 4096:
                        network = ipaddress.IPv4Network(f"{address}/24", strict=False)
                    result.add((network, address))
            except OSError:
                continue
    finally:
        control.close()
    return result


def _is_phone_stream(host: str, port: int) -> bool:
    url = f"http://{host}:{port}/video"
    try:
        with urllib.request.urlopen(url, timeout=0.8) as response:
            return response.status == 200 and "multipart" in response.headers.get(
                "Content-Type", ""
            ).lower()
    except (OSError, TimeoutError, ValueError):
        return False


def discover_phone_stream() -> str:
    """Find IP Webcam's standard MJPEG endpoint on a directly connected subnet."""
    if PHONE_STREAM_URL:
        return PHONE_STREAM_URL

    candidates = set()
    for network, local_address in _local_ipv4_networks():
        candidates.update(str(address) for address in network.hosts()
                          if str(address) != local_address)
    if not candidates:
        raise RuntimeError("No active IPv4 network found for phone camera discovery")

    print(f"[network] searching {len(candidates)} local addresses for the phone camera...",
          flush=True)
    executor = ThreadPoolExecutor(max_workers=64)
    futures = {executor.submit(_is_phone_stream, host, PHONE_CAMERA_PORT): host
               for host in candidates}
    try:
        for future in as_completed(futures, timeout=5.0):
            if future.result():
                url = f"http://{futures[future]}:{PHONE_CAMERA_PORT}/video"
                print(f"[network] phone camera found at {url}", flush=True)
                return url
    except TimeoutError:
        pass
    finally:
        executor.shutdown(wait=False, cancel_futures=True)
    raise RuntimeError(
        f"Phone camera not found on the local network (port {PHONE_CAMERA_PORT}). "
        "Check that IP Webcam is running on Android, or set TWGW_PHONE_STREAM_URL."
    )
