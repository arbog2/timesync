# -*- coding: utf-8 -*-
"""假的机房学生端，用来压教师端的状态机（不跑 UI，只看收了什么指令）。

用法：python tools/fake_student.py <ip> <host> [秒数]
连上 127.0.0.1:8900，发 HELLO，然后把收到的帧按类型打印出来。
"""
import socket
import struct
import sys
import time


def frame(payload: str) -> bytes:
    b = payload.encode("utf-8")
    return struct.pack(">I", len(b)) + b


def read_frame(sock: socket.socket):
    hdr = b""
    while len(hdr) < 4:
        part = sock.recv(4 - len(hdr))
        if not part:
            return None
        hdr += part
    n = struct.unpack(">I", hdr)[0]
    body = b""
    while len(body) < n:
        part = sock.recv(n - len(body))
        if not part:
            return None
        body += part
    return body.decode("utf-8", "replace")


def main():
    ip = sys.argv[1] if len(sys.argv) > 1 else "192.168.10.3"
    host = sys.argv[2] if len(sys.argv) > 2 else "PC-A"
    secs = float(sys.argv[3]) if len(sys.argv) > 3 else 25.0

    bind = sys.argv[4] if len(sys.argv) > 4 else ""
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.settimeout(5)
    if bind:
        s.bind((bind, 0))
    s.connect((bind if bind else "127.0.0.1", 8900))
    s.sendall(frame("\n".join([
        "HELLO",
        "token=",
        f"ip={ip}",
        f"ips={ip}",
        f"host={host}",
        "user=student",
        "ver=test",
        "offset=0",
        "",
    ])))
    print(f"[{host}] connected as {ip}", flush=True)

    deadline = time.time() + secs
    pending = b""
    while time.time() < deadline:
        try:
            s.settimeout(max(0.2, deadline - time.time()))
            data = s.recv(65536)
        except socket.timeout:
            break
        if not data:
            print(f"[{host}] closed", flush=True)
            return
        pending += data
        while True:
            if len(pending) < 4:
                break
            n = struct.unpack(">I", pending[:4])[0]
            if len(pending) < 4 + n:
                break
            payload = pending[4:4 + n].decode("utf-8", "replace")
            pending = pending[4 + n:]
            lines = payload.split("\n")
            typ = lines[0]
            fields = dict(x.split("=", 1) for x in lines[1:] if "=" in x)
            print(f"[{host}] <- {typ} {fields}", flush=True)
            if typ == "PING":
                s.sendall(frame("PONG\n"))
            if typ == "CHECKIN_START":
                s.sendall(frame(f"CHECKIN_REQ\nsid={fields.get('sid','')}\n"))


if __name__ == "__main__":
    main()
