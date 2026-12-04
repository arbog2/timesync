#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""回归验证：学生端收到附图消息后，点击缩略图能否打开大图预览。

本脚本扮演教师端（监听 8900），启动真实的 bin\\timesync.exe 学生端，
下发一条带两张 PNG 的富文本消息，然后用**真实鼠标点击**缩略图中心，
检查 LMSImgView 预览窗是否出现。

只用于本机回归，不随 exe 发布。
"""
import base64
import ctypes
import os
import socket
import struct
import subprocess
import sys
import time
import zlib
from ctypes import wintypes

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "bin")
SHOTS = os.path.join(ROOT, "docs", "screenshots")
PORT = 8900
IDC_CARD_IMG = 3005

# 用法：python tools\e2e_img_preview.py [x64|x86] [pin]
#   x86  → 跑 bin\x86\timesync.exe（Win7 32 位机器上的那个包）
#   pin  → 发常驻卡片（sticky=1）而不是需要确认的卡片
ARCH = sys.argv[1] if len(sys.argv) > 1 else "x64"
PIN = len(sys.argv) > 2 and sys.argv[2] == "pin"
STUDENT_EXE = os.path.join(BIN, "timesync.exe") if ARCH == "x64" \
              else os.path.join(BIN, "x86", "timesync.exe")
WIN_CLASS = "LMSNotifyCard"     # 常驻卡片也用同一个窗口类，只是 sticky=1
IMG_COLS = 3     # 与 src/lms_notify.c 的布局常量保持一致
IMG_TH_W = 88
IMG_TH_H = 64
IMG_GAP = 6


def thumb_center(rect, index):
    """按 lms_notify.c 的几何算第 index 张缩略图中心的屏幕坐标。"""
    col = index % IMG_COLS
    row = index // IMG_COLS
    lx = IMG_GAP + col * (IMG_TH_W + IMG_GAP) + IMG_TH_W // 2
    ly = IMG_GAP + row * (IMG_TH_H + IMG_GAP) + IMG_TH_H // 2
    return rect.left + lx, rect.top + ly

u = ctypes.windll.user32
k32 = ctypes.windll.kernel32
u.FindWindowW.restype = wintypes.HWND
u.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
u.FindWindowExW.restype = wintypes.HWND
u.FindWindowExW.argtypes = [wintypes.HWND, wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR]
u.WindowFromPoint.restype = wintypes.HWND
u.WindowFromPoint.argtypes = [wintypes.POINT]
u.SetForegroundWindow.argtypes = [wintypes.HWND]
u.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
u.SetCursorPos.argtypes = [ctypes.c_int, ctypes.c_int]
u.GetParent.restype = wintypes.HWND
u.GetParent.argtypes = [wintypes.HWND]
u.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
u.GetDlgCtrlID.argtypes = [wintypes.HWND]


# ---------------------------------------------------------------- 协议
def frame(s):
    b = s.encode("utf-8")
    return struct.pack(">I", len(b)) + b


def recvn(s, n):
    buf = b""
    while len(buf) < n:
        c = s.recv(n - len(buf))
        if not c:
            return None
        buf += c
    return buf


def recv_frame(s, timeout=8):
    s.settimeout(timeout)
    hdr = recvn(s, 4)
    if not hdr:
        return None
    n = struct.unpack(">I", hdr)[0]
    body = recvn(s, n)
    return body.decode("utf-8", "replace") if body else None


def kv_of(msg):
    d = {}
    for line in msg.split("\n")[1:]:
        if "=" in line:
            k, v = line.split("=", 1)
            d[k] = v.replace("\\n", "\n").replace("\\r", "\r").replace("\\\\", "\\")
    return d


def send(sock, kind, **f):
    lines = [kind]
    for k, v in f.items():
        v = str(v).replace("\\", "\\\\").replace("\n", "\\n").replace("\r", "\\r")
        lines.append("%s=%s" % (k, v))
    sock.sendall(frame("\n".join(lines) + "\n"))


# ---------------------------------------------------------------- PNG
def make_png(w, h, seed):
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            raw += bytes(((x * 3 + seed) % 256, (y * 5 + seed) % 256, 180))
    def chunk(t, d):
        c = t + d
        return struct.pack(">I", len(d)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(raw), 9))
            + chunk(b"IEND", b""))


def rtf_escape(text):
    """中文走 \\uN? 的 RTF Unicode 转义，避免依赖代码页。"""
    out = []
    for ch in text:
        o = ord(ch)
        if o < 0x80:
            if ch in "\\{}":
                out.append("\\" + ch)
            else:
                out.append(ch)
        else:
            if o > 0xFFFF:            # 补充平面：拆成代理对
                o -= 0x10000
                for unit in (0xD800 + (o >> 10), 0xDC00 + (o & 0x3FF)):
                    out.append("\\u%d?" % (unit - 0x10000 if unit > 32767 else unit))
            else:
                out.append("\\u%d?" % (o - 0x10000 if o > 32767 else o))
    return "".join(out)


def rtf_of(*paragraphs):
    body = []
    for i, p in enumerate(paragraphs):
        if i == 0:
            body.append("\\f0\\fs40 \\b " + rtf_escape(p) + "\\b0 ")
        else:
            body.append("\\par\\fs32 " + rtf_escape(p))
    doc = ("{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0\\fnil\\fcharset134 "
           "Microsoft YaHei;}}" + "".join(body) + "}")
    return doc.encode("ascii")


# ---------------------------------------------------------------- 工具
def shot(name):
    os.makedirs(SHOTS, exist_ok=True)
    path = os.path.join(SHOTS, name)
    ps = ("Add-Type -AssemblyName System.Windows.Forms;"
          "Add-Type -AssemblyName System.Drawing;"
          "$b=[System.Windows.Forms.Screen]::PrimaryScreen.Bounds;"
          "$bmp=New-Object System.Drawing.Bitmap $b.Width,$b.Height;"
          "$g=[System.Drawing.Graphics]::FromImage($bmp);"
          "$g.CopyFromScreen($b.Location,[System.Drawing.Point]::Empty,$b.Size);"
          "$bmp.Save('%s');" % path.replace("\\", "\\\\"))
    subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def find_by_id(root, cid):
    """在 root 子树里按控件 ID 找窗口，返回 [(hwnd, cls, rect)]。"""
    out = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def cb(h, _):
        if u.GetDlgCtrlID(h) == cid and u.IsWindowVisible(h):
            r = wintypes.RECT()
            u.GetWindowRect(h, ctypes.byref(r))
            buf = ctypes.create_unicode_buffer(64)
            u.GetClassNameW(h, buf, 64)
            out.append((h, buf.value, r))
        return True

    u.EnumChildWindows(root, cb, 0)
    return out


def write_ini():
    path = os.path.join(os.path.dirname(STUDENT_EXE), "student.e2e.ini")
    with open(path, "w", encoding="utf-8") as f:
        f.write("""; e2e 临时配置
[role]
mode = student

[link]
teacher = "127.0.0.1"
port = %d
token = ""
heartbeat = 10

[server]
address = "127.0.0.1"
port = 123

[sync]
sync_on_start = false
force_enabled = false

[netlock]
enabled = false

[watermark]
enabled = false

[guard]
enabled = false

[service]
enabled = false

[log]
file_enabled = true
file_path = "%s"
level = "debug"
""" % (PORT, os.path.join(os.path.dirname(STUDENT_EXE), "student.e2e.log")
       .replace("\\", "\\\\")))
    return path


def main():
    ini = write_ini()
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", PORT))
    srv.listen(4)
    srv.settimeout(40)

    print("学生端 = %s" % STUDENT_EXE)
    stu = subprocess.Popen([STUDENT_EXE, "--config", ini],
                           cwd=os.path.dirname(STUDENT_EXE))
    conn = None
    rc = 1
    try:
        print("等待学生端连入 %d ..." % PORT)
        conn, addr = srv.accept()
        print("  已连接", addr)
        hello = recv_frame(conn, 10)
        print("  <-", hello.split("\n")[0] if hello else None)
        send(conn, "HELLO_OK", tver="1.1.0", time=int(time.time()))

        sess = int(time.time()) & 0x7FFF or 1
        mid = int(time.time() * 1000) & 0xFFFF or 1

        imgs = [make_png(160, 120, 0), make_png(200, 90, 120),
                make_png(120, 160, 60), make_png(180, 180, 200)]
        rtf = rtf_of("第一节课 9:00 开始，请带好身份证",
                     "点缩略图看大图")

        # 块目录：rtf 块在前，图片块在后，与教师端一致
        CH = 16 * 1024
        chunks = []
        for off in range(0, len(rtf), CH):
            chunks.append((0, 0, off, min(CH, len(rtf) - off)))
        for i, p in enumerate(imgs):
            for off in range(0, len(p), CH):
                chunks.append((1, i, off, min(CH, len(p) - off)))

        send(conn, "MSG_RICH_BEGIN", id=mid, s=sess,
             need_ack=0 if PIN else 1, sticky=1 if PIN else 0,
             rtf_len=len(rtf), img_n=len(imgs), total=len(chunks),
             img_len=",".join(str(len(p)) for p in imgs),
             img_w="160,200,120,180",
             img_h="120,90,160,180",
             title="点击缩略图预览")

        sent = set()
        deadline = time.time() + 25
        while time.time() < deadline and len(sent) < len(chunks):
            try:
                msg = recv_frame(conn, 3)
            except socket.timeout:
                continue
            if not msg:
                break
            t = msg.split("\n", 1)[0]
            d = kv_of(msg)
            if t == "MSG_RICH_ACK":
                seq = int(d.get("seq", "-1"))
                if seq < 0 or seq >= len(chunks):
                    continue
                seg, idx, off, ln = chunks[seq]
                data = rtf[off:off + ln] if seg == 0 else imgs[idx][off:off + ln]
                send(conn, "MSG_RICH_CHUNK", id=mid, s=sess, seq=seq,
                     seg=seg, idx=idx, data=base64.b64encode(data).decode())
                sent.add(seq)
            elif t == "MSG_ACK":
                print("  <- MSG_ACK", d)
        missed = len(chunks) - len(sent)
        print("  分块下发完毕：%d/%d 块%s" % (len(sent), len(chunks),
                                             "" if not missed else "（缺 %d）" % missed))
        send(conn, "MSG_RICH_END", id=mid, s=sess)

        # ---- 等卡片 ----
        card = None
        for _ in range(40):
            card = u.FindWindowW("LMSNotifyCard", None)
            if not card:
                card = u.FindWindowW("LMSNotifyCard", "")
            if card:
                break
            time.sleep(0.25)
        if not card:
            print("!! 卡片没出现")
            shot("e2e-img-no-card.png")
            return 2
        print("  卡片 hwnd =", card)
        time.sleep(1.0)
        shot("e2e-img-card.png")

        bars = find_by_id(card, IDC_CARD_IMG)
        print("  图片区窗口:", [(hex(h), c, (r.left, r.top, r.right, r.bottom))
                               for h, c, r in bars])
        if not bars:
            print("!! 没找到 IDC_CARD_IMG 子窗口")
            return 3
        bar, cls, r = bars[0]
        cx, cy = thumb_center(r, 0)

        hit = u.WindowFromPoint(wintypes.POINT(cx, cy))
        print("  屏幕(%d,%d) 命中窗口 = %s (图片区自身=%s)"
              % (cx, cy, hex(hit) if hit else "None", hit == bar))
        if hit != bar:
            print("  注：命中的是 %s，改为对图片区句柄直接投递点击" % (hex(hit) if hit else "None"))

        # ---- 真实鼠标点击 ----
        u.SetForegroundWindow(card)
        u.SetCursorPos(cx, cy)
        time.sleep(0.3)
        u.mouse_event(0x0002, 0, 0, 0, 0)   # LEFTDOWN
        time.sleep(0.08)
        u.mouse_event(0x0004, 0, 0, 0, 0)   # LEFTUP
        time.sleep(1.2)

        view = u.FindWindowW("LMSImgView", None)
        print("  预览窗 LMSImgView =", view)
        shot("e2e-img-preview.png")
        if not view:
            print("!! 点击后没有出现预览窗")
            return 5

        vr = wintypes.RECT()
        u.GetWindowRect(view, ctypes.byref(vr))
        print("  预览窗尺寸 %dx%d" % (vr.right - vr.left, vr.bottom - vr.top))
        ctypes.windll.user32.PostMessageW(view, 0x0010, 0, 0)  # WM_CLOSE
        time.sleep(0.6)
        print("  预览窗已关闭 =>", u.FindWindowW("LMSImgView", None))

        # ---- 再点第二张图（两条缩略图在同一个条里，验证下标映射）----
        cx2, cy2 = thumb_center(r, 1)
        u.SetCursorPos(cx2, cy2)
        time.sleep(0.25)
        u.mouse_event(0x0002, 0, 0, 0, 0)
        time.sleep(0.08)
        u.mouse_event(0x0004, 0, 0, 0, 0)
        time.sleep(1.0)
        v2 = u.FindWindowW("LMSImgView", None)
        print("  第二张缩略图中心(%d,%d) → 预览窗 = %s" % (cx2, cy2, v2))
        if not v2:
            print("!! 第二张图点不开")
            return 6
        shot("e2e-img-preview-2.png")
        u.PostMessageW(v2, 0x0010, 0, 0)
        time.sleep(0.4)

        # ---- 点空白处不应弹窗 ----
        u.SetCursorPos(r.right - 6, r.top + 6)
        time.sleep(0.2)
        u.mouse_event(0x0002, 0, 0, 0, 0)
        u.mouse_event(0x0004, 0, 0, 0, 0)
        time.sleep(0.8)
        vblank = u.FindWindowW("LMSImgView", None)
        print("  点空白角落 → 预览窗 =", vblank, "(应为 None)")
        if vblank:
            print("!! 空白处也弹了预览")
            return 7

        # ---- 双击兜底 ----
        u.SetCursorPos(cx, cy)
        time.sleep(0.2)
        u.mouse_event(0x0002, 0, 0, 0, 0); u.mouse_event(0x0004, 0, 0, 0, 0)
        time.sleep(0.05)
        u.mouse_event(0x0002, 0, 0, 0, 0); u.mouse_event(0x0004, 0, 0, 0, 0)
        time.sleep(1.0)
        v3 = u.FindWindowW("LMSImgView", None)
        print("  双击预览窗 =", v3)
        if v3:
            u.PostMessageW(v3, 0x0010, 0, 0)

        print("E2E 预览 OK")
        rc = 0
    finally:
        if conn:
            try:
                conn.close()
            except Exception:
                pass
        srv.close()
        stu.terminate()
        time.sleep(0.5)
    return rc


if __name__ == "__main__":
    sys.exit(main())
