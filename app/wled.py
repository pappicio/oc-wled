"""WLED link: JSON API for info/power, UDP realtime (DNRGB) for frames."""
import json
import socket
import urllib.request

from netutil import CachedResolver
from effects import to_bytes

MAX_PER_PACKET = 489  # DNRGB: 1 + 1 + 2 header bytes, 3 per LED, 1472-byte payload


def packets(frame, timeout_s, offset=0):
    """UDP payloads (WLED DNRGB, protocol 4) carrying the frame from LED `offset`."""
    data = to_bytes(frame)
    out = []
    total = len(data) // 3
    for start in range(0, total, MAX_PER_PACKET):
        count = min(MAX_PER_PACKET, total - start)
        index = offset + start
        head = bytes((4, max(0, min(255, int(timeout_s))), (index >> 8) & 255, index & 255))
        out.append(head + data[start * 3:(start + count) * 3])
    return out


class WledLink:
    def __init__(self, resolver=None):
        self.resolver = resolver or CachedResolver(ttl=60.0)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.address = None
        self.info = None

    def ip(self, host):
        address = self.resolver.get(host) if host else None
        self.address = address
        return address

    def _url(self, host, path):
        address = self.ip(host)
        if address is None:
            raise OSError("cannot resolve " + str(host))
        text = "[%s]" % address.compressed if address.version == 6 else address.compressed
        return "http://%s%s" % (text, path)

    def fetch_info(self, host, timeout=3.0):
        with urllib.request.urlopen(self._url(host, "/json/info"), timeout=timeout) as response:
            self.info = json.load(response)
        return self.info

    def post_state(self, host, state, timeout=3.0):
        request = urllib.request.Request(
            self._url(host, "/json/state"), data=json.dumps(state).encode("utf-8"),
            headers={"Content-Type": "application/json"}, method="POST")
        with urllib.request.urlopen(request, timeout=timeout) as response:
            response.read()

    def send(self, host, port, frame, timeout_s, offset=0):
        address = self.ip(host)
        if address is None or address.version != 4:
            return False
        try:
            for payload in packets(frame, timeout_s, offset):
                self.sock.sendto(payload, (address.compressed, port))
            return True
        except OSError:
            return False
