"""端到端验证：真实 teacher.exe + 模拟学生端，检查富文本消息的分块下发。"""
import socket, struct, subprocess, time, ctypes, sys
from ctypes import wintypes

try:
    ctypes.windll.shcore.SetProcessDpiAwareness(2)
except Exception:
    pass

u = ctypes.windll.user32
u.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int,
                           ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_uint]
u.SetClipboardData.argtypes = [ctypes.c_uint, ctypes.c_void_p]
u.SetClipboardData.restype = ctypes.c_void_p
u.GetDlgItem.argtypes = [wintypes.HWND, ctypes.c_int]
u.GetDlgItem.restype = wintypes.HWND
u.SendMessageW.argtypes = [wintypes.HWND, ctypes.c_uint, ctypes.c_size_t, ctypes.c_void_p]
u.SendMessageW.restype = ctypes.c_ssize_t

PORT = 8900


def frame(payload: str) -> bytes:
    b = payload.encode('utf-8')
    return struct.pack('>I', len(b)) + b


def unframe(buf):
    if len(buf) < 4:
        return None, buf
    n = struct.unpack('>I', buf[:4])[0]
    if len(buf) < 4 + n:
        return None, buf
    return buf[4:4 + n].decode('utf-8', 'replace'), buf[4 + n:]


def read_msg(sock, want=None, timeout=10):
    sock.settimeout(timeout)
    buf = b''
    end = time.time() + timeout
    while time.time() < end:
        try:
            data = sock.recv(65536)
        except socket.timeout:
            break
        if not data:
            break
        buf += data
        while True:
            msg, buf = unframe(buf)
            if msg is None:
                break
            t = msg.split('\n', 1)[0]
            print('  <-', t)
            if want is None or t == want:
                return msg
    return None


def find_child_by_id(root, cid):
    """按 GetDlgItem 的语义在整棵子树里找控件 ID。"""
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def cb(h, _):
        if u.GetDlgCtrlID(h) == cid:
            found.append(h)
        return True

    u.EnumChildWindows(root, cb, 0)
    return found[0] if found else None


IDC_RICH_BODY = 1260
IDC_RICH_B = 1262
IDC_BTN_SEND_ALL = 1104   # 实际值在下面用 resource.h 校正

p = subprocess.Popen([r'D:\code\time\bin\teacher.exe'], cwd=r'D:\code\time\bin')
sock = None
try:
    time.sleep(4.0)
    main = u.FindWindowW(None, '机房管理（教师端）')
    u.ShowWindow(main, 9)
    u.BringWindowToTop(main)
    u.SetForegroundWindow(main)
    u.SetWindowPos(main, 0, 200, 80, 1200, 820, 0x0040)
    time.sleep(1.0)

    # ---- 模拟学生端连上去 ----
    sock = socket.create_connection(('127.0.0.1', PORT), timeout=10)
    sock.sendall(frame('\n'.join([
        'HELLO',
        'token=',
        'ip=10.0.0.99',
        'ips=10.0.0.99',
        'host=E2E-STU',
        'user=stu',
        'ver=1.0.0',
        'build=1.0.0.0',
        'arch=x64',
        'cap=msgrecall,update,rebootos,richmsg',
        'boot=1',
        'sysboot=1',
        '',
    ])))
    hello_ok = read_msg(sock, 'HELLO_OK', 8)
    if not hello_ok:
        print('!! no HELLO_OK')
        sys.exit(1)
    time.sleep(0.8)

    # ---- 在教师端里写正文并加粗 ----
    body = find_child_by_id(main, IDC_RICH_BODY)
    if not body:
        print('!! rich body not found')
        sys.exit(2)
    _txt = ctypes.create_unicode_buffer('第一节课 9:00 开始\n请带好身份证')
    u.SendMessageW(body, 0x000C, 0, ctypes.cast(_txt, ctypes.c_void_p))
    time.sleep(0.4)
    # 全选 + 点加粗
    u.SendMessageW(body, 0x00B1, 0, -1)      # EM_SETSEL 0,-1
    bold = find_child_by_id(main, IDC_RICH_B)
    if not bold:
        print('!! bold button not found')
        sys.exit(3)
    u.SendMessageW(bold, 0x00F5, 0, 0)       # BM_CLICK
    time.sleep(0.5)

    # ---- 往剪贴板放一张 64x48 的测试图（CF_DIB）----
    import struct as _st
    W, H = 64, 48
    row = ((W * 3 + 3) // 4) * 4
    pixels = bytearray()
    for y in range(H):
        for x in range(W):
            pixels += bytes(((x * 4) % 256, (y * 5) % 256, 200))
        pixels += b'\x00' * (row - W * 3)
    hdr = _st.pack('<IiiHHIIiiII', 40, W, -H, 1, 24, 0, len(pixels),
                   2835, 2835, 0, 0)
    dib = hdr + bytes(pixels)
    u.OpenClipboard(None)
    u.EmptyClipboard()
    k32 = ctypes.WinDLL('kernel32', use_last_error=True)
    k32.GlobalAlloc.restype = ctypes.c_void_p
    k32.GlobalLock.argtypes = [ctypes.c_void_p]
    k32.GlobalLock.restype = ctypes.c_void_p
    k32.GlobalUnlock.argtypes = [ctypes.c_void_p]
    k32.GlobalUnlock.restype = ctypes.c_int
    gm = ctypes.c_void_p(k32.GlobalAlloc(0x0002, len(dib)))   # GMEM_MOVEABLE
    ptr = k32.GlobalLock(gm)
    ctypes.memmove(ptr, dib, len(dib))
    k32.GlobalUnlock(gm)
    ok = u.SetClipboardData(9, gm)            # CF_DIB
    u.CloseClipboard()
    u.OpenClipboard(None)
    print('  >> SetClipboardData=%s CF_DIB available=%s' % (
        bool(ok), bool(u.IsClipboardFormatAvailable(9))))
    u.CloseClipboard()
    print('  >> clipboard: CF_DIB %dx%d (%d bytes)' % (W, H, len(dib)))

    # ---- 模拟粘贴图片（走 RichEdit 的 WM_PASTE 拦截）----
    u.SendMessageW(body, 0x0302, 0, 0)      # WM_PASTE
    time.sleep(1.0)

    # ---- 点「全体广播」 ----
    send_all = find_child_by_id(main, 0)
    # 真正的 ID 从 resource.h 拿不到，这里按文本找
    hits = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def cb2(h, _):
        buf = ctypes.create_unicode_buffer(64)
        u.GetWindowTextW(h, buf, 64)
        if buf.value in ('全体广播', '发给选中'):
            hits.append((h, buf.value))
        return True

    u.EnumChildWindows(main, cb2, 0)
    target = None
    for h, txt in hits:
        if txt == '全体广播':
            target = h
    if not target:
        print('!! 全体广播 button not found, hits=', hits)
        sys.exit(4)
    u.SendMessageW(target, 0x00F5, 0, 0)      # BM_CLICK
    print('  >> clicked 全体广播')

    # ---- 收分块 ----
    rtf = b''
    imgs = {}
    total = None
    deadline = time.time() + 30
    sock.settimeout(3)
    buf = b''
    while time.time() < deadline:
        try:
            data = sock.recv(65536)
            if not data:
                break
            buf += data
        except socket.timeout:
            continue
        while True:
            msg, buf = unframe(buf)
            if msg is None:
                break
            lines = msg.split('\n')
            t = lines[0]
            kv = {}
            for line in lines[1:]:
                if '=' in line:
                    k, v = line.split('=', 1)
                    kv[k] = v.replace('\\n', '\n').replace('\\r', '\r').replace('\\\\', '\\')
            if t == 'MSG_RICH_BEGIN':
                total = int(kv.get('total', '0'))
                print('  BEGIN total=%s rtf_len=%s img_n=%s' % (
                    kv.get('total'), kv.get('rtf_len'), kv.get('img_n')))
                rtf_len = int(kv.get('rtf_len', '0'))
                rtf = bytearray(rtf_len)
                img_n = int(kv.get('img_n', '0'))
                lens = [int(x) for x in kv.get('img_len', '').split(',') if x]
                for i, L in enumerate(lens):
                    imgs[i] = bytearray(L)
                got = 0
                sock.sendall(frame('\n'.join(['MSG_RICH_ACK', 'id=%s' % kv.get('id'),
                                              's=%s' % kv.get('s'), 'seq=0', ''])))
            elif t == 'MSG_RICH_CHUNK':
                import base64
                seq = int(kv.get('seq', '0'))
                seg = int(kv.get('seg', '0'))
                idx = int(kv.get('idx', '0'))
                raw = base64.b64decode(kv.get('data', ''))
                if seg == 0:
                    rtf[got:got + len(raw)] = raw
                else:
                    imgs[idx][got:got + len(raw)] = raw
                got += len(raw)
                sock.sendall(frame('\n'.join(['MSG_RICH_ACK', 'id=%s' % kv.get('id'),
                                              's=%s' % kv.get('s'), 'seq=%d' % (seq + 1), ''])))
                print('  CHUNK seq=%d seg=%d idx=%d len=%d' % (seq, seg, idx, len(raw)))
            elif t == 'MSG_RICH_END':
                print('  END reached')
                deadline = 0
                break
            elif t == 'MSG':
                print('  !! got plain MSG (unexpected):', kv.get('body', '')[:60])
                deadline = 0
                break
        if deadline == 0:
            break

    print('\n=== 收到的富文本 ===')
    txt = bytes(rtf).decode('ascii', 'replace')
    print('rtf bytes:', len(bytes(rtf)))
    print(txt[:400])
    print('images:', {k: len(v) for k, v in imgs.items()})
    print('BOLD in rtf:', '\\b' in txt)
finally:
    if sock:
        sock.close()
    p.terminate()
    time.sleep(0.5)
    print('done')
