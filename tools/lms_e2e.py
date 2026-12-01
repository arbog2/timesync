#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""机房管理协议联调脚本：扮演教师端，驱动学生端完成
   消息确认 / 远程配置 / 守护策略 / 签到 四条链路。

   只用于本机回归，不随 exe 发布。"""
import ctypes
import os
import socket
import struct
import subprocess
import sys
import time

HOST = "127.0.0.1"
PORT = 8900
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SHOTS = os.path.join(ROOT, "docs", "screenshots")

user32 = ctypes.windll.user32
user32.FindWindowW.restype = ctypes.c_void_p
user32.FindWindowW.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p]
user32.FindWindowExW.restype = ctypes.c_void_p
user32.FindWindowExW.argtypes = [ctypes.c_void_p, ctypes.c_void_p,
                                 ctypes.c_wchar_p, ctypes.c_wchar_p]
user32.SendMessageW.argtypes = [ctypes.c_void_p, ctypes.c_uint,
                                ctypes.c_void_p, ctypes.c_void_p]
BM_CLICK = 0x00F5


def recvn(s, n):
    buf = b""
    while len(buf) < n:
        chunk = s.recv(n - len(buf))
        if not chunk:
            return None
        buf += chunk
    return buf


def recv_frame(s):
    hdr = recvn(s, 4)
    if not hdr:
        return None
    n = struct.unpack(">I", hdr)[0]
    body = recvn(s, n)
    if body is None:
        return None
    return body.decode("utf-8", "replace")


def send_frame(s, payload):
    body = payload.encode("utf-8")
    s.sendall(struct.pack(">I", len(body)) + body)


def msg(kind, **fields):
    lines = [kind]
    for k, v in fields.items():
        v = str(v).replace("\\", "\\\\").replace("\n", "\\n").replace("\r", "\\r")
        lines.append("%s=%s" % (k, v))
    return "\n".join(lines) + "\n"


def wait_for(s, wanted, timeout=10):
    end = time.time() + timeout
    while time.time() < end:
        s.settimeout(max(0.2, end - time.time()))
        try:
            p = recv_frame(s)
        except socket.timeout:
            break
        if p is None:
            print("socket closed")
            return None
        head = p.split("\n", 1)[0]
        print("  <-", head)
        if head == wanted:
            return p
    print("  !! timeout waiting for", wanted)
    return None


def shot(name):
    os.makedirs(SHOTS, exist_ok=True)
    path = os.path.join(SHOTS, name)
    ps = (
        "Add-Type -AssemblyName System.Windows.Forms;"
        "Add-Type -AssemblyName System.Drawing;"
        "$b=[System.Windows.Forms.Screen]::PrimaryScreen.Bounds;"
        "$bmp=New-Object System.Drawing.Bitmap $b.Width,$b.Height;"
        "$g=[System.Drawing.Graphics]::FromImage($bmp);"
        "$g.CopyFromScreen($b.Location,[System.Drawing.Point]::Empty,$b.Size);"
        "$bmp.Save('%s');" % path.replace("\\", "\\\\")
    )
    subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    print("  screenshot ->", path)


def click_button(window_class, timeout=6):
    end = time.time() + timeout
    while time.time() < end:
        hwnd = user32.FindWindowW(window_class, None)
        if hwnd:
            btn = user32.FindWindowExW(hwnd, None, "Button", None)
            if btn:
                user32.SendMessageW(btn, BM_CLICK, 0, 0)
                print("  clicked", window_class)
                return True
        time.sleep(0.3)
    print("  !! window/button not found:", window_class)
    return False


def main():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((HOST, PORT))
    srv.listen(4)
    srv.settimeout(40)
    print("listening", PORT)

    conn, addr = srv.accept()
    conn.settimeout(10)
    print("accepted", addr)

    hello = wait_for(conn, "HELLO", 10)
    if not hello:
        return 1
    print(hello)

    send_frame(conn, msg("HELLO_OK", tver="1.0.0", time=int(time.time())))

    # 教师端会话号：id 只在一次教师端进程内唯一，学生端按 (session,id) 去重和撤回。
    # 每次跑脚本都换一个，避免学生端把上次跑过的同 id 消息当成重复直接 ACK。
    sess = int(time.time()) & 0x7FFF or 1
    base = int(time.time() * 1000) & 0xFFFF or 1

    # 1) 需确认消息
    send_frame(conn, msg("MSG", id=base, s=sess, need_ack=1,
                         title="考试须知",
                         body="请仔细阅读考试须知。\n第一场考试 9:00 开始，迟到 15 分钟不得入场。"))
    time.sleep(1.5)
    shot("lms-msg.png")
    if not click_button("LMSNotifyCard"):
        return 2
    if not wait_for(conn, "MSG_ACK", 8):
        return 3

    # 2) 远程配置
    send_frame(conn, msg("CFG_SET", ver=1,
                         **{
                             "server.address": "127.0.0.1",
                             "server.port": "123",
                             "sync.interval_minutes": "33",
                             "sync.retry_seconds": "7",
                             "sync.force_enabled": "true",
                             "watermark.enabled": "false",
                         }))
    if not wait_for(conn, "CFG_ACK", 12):
        return 4

    # 3) 守护策略
    send_frame(conn, msg("GUARD_SET", ver=1, **{
        "guard.enabled": "true",
        "guard.interval_ms": "1000",
        "nkeep": "0",
        "nblock": "0",
    }))
    if not wait_for(conn, "GUARD_ACK", 8):
        return 5

    # 4) 签到
    send_frame(conn, msg("CHECKIN_START", sid="S001", name="张三",
                         cls="计算机1班", deadline="120"))
    time.sleep(1.8)
    shot("lms-checkin.png")
    if not click_button("LMSCheckinCard"):
        return 6
    req = wait_for(conn, "CHECKIN_REQ", 8)
    if not req:
        return 7
    send_frame(conn, msg("CHECKIN_RESULT", ok=1, msg="签到成功"))
    time.sleep(2.5)
    hwnd = user32.FindWindowW("LMSCheckinCard", None)
    print("  checkin window after ack:", hwnd)

    send_frame(conn, msg("CHECKIN_STOP", reason="测试结束"))
    time.sleep(0.5)

    # 5) 消息撤回：弹出后不点确认，直接 CLEAR，卡片应消失并回执 revoked
    rid = base + 1
    send_frame(conn, msg("MSG", id=rid, s=sess, need_ack=1,
                         title="撤回测试", body="这条消息马上会被撤回，卡片应自动关闭。"))
    time.sleep(1.2)
    hwnd = user32.FindWindowW("LMSNotifyCard", None)
    print("  msg card before recall:", hwnd)
    if not hwnd:
        print("  !! recall case: card did not appear")
        return 8

    send_frame(conn, msg("MSG_CLEAR", id=rid, s=sess, why="recall"))
    time.sleep(1.2)
    hwnd = user32.FindWindowW("LMSNotifyCard", None)
    print("  msg card after recall:", hwnd)
    if hwnd:
        print("  !! recall case: card still on screen")
        return 9

    ack = wait_for(conn, "MSG_ACK", 5)
    if not ack or "revoked" not in ack:
        print("  !! recall case: missing revoked ack")
        return 10
    print("  recall ack:", ack.replace("\n", " | "))

    conn.close()
    srv.close()
    print("E2E OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
