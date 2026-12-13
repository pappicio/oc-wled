#!/usr/bin/env python3
import socket
import subprocess
import threading

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.bind(("127.0.0.1", 21324))
sock.settimeout(4)
received = []
def reader():
    try:
        while len(received) < 2:
            received.append(sock.recvfrom(2048)[0])
    except socket.timeout:
        pass
thread = threading.Thread(target=reader)
thread.start()
try:
    subprocess.run(["./test_wled_udp"], check=True)
    thread.join()
    assert len(received) == 2, len(received)
    assert received[0][:4] == bytes((4, 255, 0, 10))
    assert len(received[0]) == 4 + 489 * 3
    assert received[1][:4] == bytes((4, 255, 1, 243))  # offset 10 + 489 = 499
    assert len(received[1]) == 4 + 11 * 3
    print("DNRGB packet headers/splitting: passed")
finally:
    sock.close()
