"""Name resolution. oc_net.py knows the SBC; for other .local names, that the Creator libc cannot resolve, Avahi."""
import ipaddress
import socket
import subprocess
import time

import oc_net

AVAHI_RESOLVER = "/opt/bin/avahi-resolve-host-name"


def resolve_host(host):
    """ip_address object for a name or address, or None."""
    host = str(host or "").strip()
    if not host:
        return None
    try:
        return ipaddress.ip_address(host)
    except ValueError:
        pass
    known = oc_net.known(host)
    if known:
        return ipaddress.ip_address(known)
    try:
        result = subprocess.run(
            [AVAHI_RESOLVER, "-4", host], stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, universal_newlines=True, timeout=10)
        parts = result.stdout.split()
        if result.returncode == 0 and len(parts) >= 2:
            return ipaddress.ip_address(parts[1])
    except (OSError, ValueError, subprocess.SubprocessError):
        pass
    try:
        return ipaddress.ip_address(socket.gethostbyname(host))
    except (OSError, ValueError):
        return None


def is_lan(address):
    return address is not None and (address.is_private or address.is_link_local)


class CachedResolver:
    """Resolve a name at most every ttl seconds; keep the last good answer."""

    def __init__(self, ttl=60.0, resolver=resolve_host, clock=time.monotonic):
        self.ttl = ttl
        self.resolver = resolver
        self.clock = clock
        self._host = None
        self._address = None
        self._stamp = -1e9

    def get(self, host):
        now = self.clock()
        if host != self._host:
            self._host, self._address, self._stamp = host, None, -1e9
        if self._address is None or now - self._stamp >= self.ttl:
            found = self.resolver(host)
            self._stamp = now if found else now - self.ttl + 5.0  # retry soon on failure
            if found:
                self._address = found
        return self._address
