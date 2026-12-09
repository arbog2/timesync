#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

#include "lms_net.h"
#include "util.h"

/* ------------------------------------------------------------------ */
/* 缓冲                                                                */
/* ------------------------------------------------------------------ */

void lms_buf_init(lms_buf_t* b) {
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void lms_buf_free(lms_buf_t* b) {
    if (b->p) free(b->p);
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void lms_buf_clear(lms_buf_t* b) {
    b->len = 0;
}

bool lms_buf_reserve(lms_buf_t* b, int need) {
    if (need <= b->cap) return true;
    int cap = b->cap ? b->cap : 1024;
    while (cap < need) {
        if (cap > 512 * 1024) { cap = need; break; }
        cap *= 2;
    }
    char* p = (char*)realloc(b->p, (size_t)cap);
    if (!p) return false;
    b->p = p;
    b->cap = cap;
    return true;
}

bool lms_buf_append(lms_buf_t* b, const void* data, int n) {
    if (n <= 0) return true;
    if (n > LMS_MAX_FRAME * 2) return false;
    /* 多留 1 字节并补 0：消息体后面要用 strchr/strlen 解析，
       不补终止符就会读到堆里的垃圾。 */
    if (!lms_buf_reserve(b, b->len + n + 1)) return false;
    memcpy(b->p + b->len, data, (size_t)n);
    b->len += n;
    b->p[b->len] = '\0';
    return true;
}

bool lms_buf_appendf(lms_buf_t* b, const char* fmt, ...) {
    char tmp[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)sizeof(tmp) - 1;
    if (n > (int)sizeof(tmp) - 1) n = (int)sizeof(tmp) - 1;
    return lms_buf_append(b, tmp, n);
}

void lms_buf_consume(lms_buf_t* b, int n) {
    if (n <= 0) return;
    if (n >= b->len) { b->len = 0; return; }
    memmove(b->p, b->p + n, (size_t)(b->len - n));
    b->len -= n;
}

/* ------------------------------------------------------------------ */
/* 帧                                                                  */
/* ------------------------------------------------------------------ */

bool lms_frame_push(lms_buf_t* out, const char* payload, int len) {
    if (!payload || len <= 0 || len > LMS_MAX_FRAME) return false;
    if (!lms_buf_reserve(out, out->len + 4 + len)) return false;
    unsigned char hdr[4];
    hdr[0] = (unsigned char)((unsigned)len >> 24);
    hdr[1] = (unsigned char)((unsigned)len >> 16);
    hdr[2] = (unsigned char)((unsigned)len >> 8);
    hdr[3] = (unsigned char)((unsigned)len);
    memcpy(out->p + out->len, hdr, 4);
    out->len += 4;
    memcpy(out->p + out->len, payload, (size_t)len);
    out->len += len;
    return true;
}

int lms_frame_pop(lms_buf_t* in, char* out, int cap) {
    if (in->len < 4) return 0;
    const unsigned char* h = (const unsigned char*)in->p;
    unsigned len = ((unsigned)h[0] << 24) | ((unsigned)h[1] << 16) |
                   ((unsigned)h[2] << 8)  | (unsigned)h[3];
    if (len == 0 || len > LMS_MAX_FRAME) return -1;
    if (in->len < (int)(4 + len)) return 0;
    if (cap <= 0 || (int)len + 1 > cap) return -1;

    memcpy(out, in->p + 4, len);
    out[len] = '\0';
    lms_buf_consume(in, (int)(4 + len));
    return 1;
}

/* ------------------------------------------------------------------ */
/* 转义                                                                */
/* ------------------------------------------------------------------ */

void lms_escape(const char* in, char* out, int cap) {
    int o = 0;
    if (cap <= 0) return;
    for (const char* p = in ? in : ""; *p && o < cap - 3; p++) {
        if (*p == '\\') { out[o++] = '\\'; out[o++] = '\\'; }
        else if (*p == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else if (*p == '\r') { out[o++] = '\\'; out[o++] = 'r'; }
        else out[o++] = *p;
    }
    out[o] = '\0';
}

void lms_unescape(const char* in, char* out, int cap) {
    int o = 0;
    if (cap <= 0) return;
    const char* p = in ? in : "";
    for (; *p && o < cap - 1; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n') out[o++] = '\n';
            else if (*p == 'r') out[o++] = '\r';
            else out[o++] = *p;
        } else {
            out[o++] = *p;
        }
    }
    /* 被截断时不能停在半个汉字中间，否则界面转宽字符后是乱码 */
    if (*p) {
        int end = o;
        while (end > 0 && ((unsigned char)out[end - 1] & 0xC0) == 0x80) end--;
        if (end > 0) {
            unsigned char lead = (unsigned char)out[end - 1];
            int need = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
            if ((end - 1) + need > o) end--;
        }
        o = end;
    }
    out[o] = '\0';
}

/* ------------------------------------------------------------------ */
/* 消息                                                                */
/* ------------------------------------------------------------------ */

void lms_msg_init(lms_msg_t* m, const char* type) {
    lms_buf_init(&m->b);
    lms_buf_append(&m->b, type, (int)strlen(type));
    lms_buf_append(&m->b, "\n", 1);
}

/* 边转义边追加。值可能远大于 LMS_MAX_UI_DATA（更新包的分块就是 20KB+），
   以前先转义到 8KB 的固定缓冲，长值会被悄悄截断——发送端和接收端各截一次，
   结果就是学生端收到的字节数永远小于文件大小。 */
static void buf_append_escaped(lms_buf_t* b, const char* s) {
    if (!s || !*s) return;
    const char* run = s;
    for (const char* p = s; ; p++) {
        char c = *p;
        if (c == '\0') {
            if (p > run) lms_buf_append(b, run, (int)(p - run));
            break;
        }
        if (c == '\\' || c == '\n' || c == '\r') {
            if (p > run) lms_buf_append(b, run, (int)(p - run));
            if (c == '\\')      lms_buf_append(b, "\\\\", 2);
            else if (c == '\n') lms_buf_append(b, "\\n", 2);
            else                lms_buf_append(b, "\\r", 2);
            run = p + 1;
        }
    }
}

void lms_msg_add(lms_msg_t* m, const char* key, const char* val) {
    lms_buf_append(&m->b, key, (int)strlen(key));
    lms_buf_append(&m->b, "=", 1);
    buf_append_escaped(&m->b, val);
    lms_buf_append(&m->b, "\n", 1);
}

void lms_msg_add_int(lms_msg_t* m, const char* key, long long v) {
    char tmp[32];
    _snprintf(tmp, sizeof(tmp), "%lld", v);
    tmp[sizeof(tmp) - 1] = '\0';
    lms_msg_add(m, key, tmp);
}

void lms_msg_free(lms_msg_t* m) {
    lms_buf_free(&m->b);
}

const char* lms_msg_type(const char* payload) {
    static char type[64];
    type[0] = '\0';
    if (!payload) return type;
    const char* nl = strchr(payload, '\n');
    int n = nl ? (int)(nl - payload) : (int)strlen(payload);
    if (n >= (int)sizeof(type)) n = (int)sizeof(type) - 1;
    memcpy(type, payload, (size_t)n);
    type[n] = '\0';
    /* 去掉 \r */
    while (n > 0 && (type[n - 1] == '\r' || type[n - 1] == ' ')) type[--n] = '\0';
    return type;
}

bool lms_msg_get(const char* payload, const char* key, char* out, int cap) {
    if (!payload || !key || !out || cap <= 0) return false;
    out[0] = '\0';
    const char* line = strchr(payload, '\n');
    if (!line) return false;
    line++;
    size_t klen = strlen(key);
    while (*line) {
        const char* end = strchr(line, '\n');
        int len = end ? (int)(end - line) : (int)strlen(line);
        while (len > 0 && line[len - 1] == '\r') len--;
        if (len > (int)klen && line[klen] == '=' && strncmp(line, key, klen) == 0) {
            /* 值可能超过 LMS_MAX_UI_DATA（更新块 21KB+），不能再用 8KB 栈缓冲：
               短值走栈，长值临时分配，否则长值会被截断成"看起来合法"的半个串。 */
            int vlen = len - (int)klen - 1;
            char small[1024];
            char* raw = (vlen < (int)sizeof(small))
                        ? small
                        : (char*)malloc((size_t)vlen + 1);
            if (!raw) return false;
            memcpy(raw, line + klen + 1, (size_t)vlen);
            raw[vlen] = '\0';
            lms_unescape(raw, out, cap);
            if (raw != small) free(raw);
            return true;
        }
        if (!end) break;
        line = end + 1;
    }
    return false;
}

int lms_msg_get_int(const char* payload, const char* key, int def) {
    char tmp[64];
    if (!lms_msg_get(payload, key, tmp, sizeof(tmp)) || !tmp[0]) return def;
    /* strtol + 钳制到 int 区间：atoi 对超范围输入的行为不可移植（回绕/截断），
       网络输入的长度类字段回绕成负数曾是真实绕过面，故在此统一收口。 */
    char* end = NULL;
    long v = strtol(tmp, &end, 10);
    if (end == tmp) return def;
    if (v > 2147483647L) v = 2147483647L;
    if (v < (-2147483647L - 1L)) v = (-2147483647L - 1L);
    return (int)v;
}

/* ------------------------------------------------------------------ */
/* socket                                                              */
/* ------------------------------------------------------------------ */

bool lms_set_nonblock(SOCKET s) {
    u_long nb = 1;
    return ioctlsocket(s, FIONBIO, &nb) == 0;
}

SOCKET lms_connect(const char* host, int port, int timeout_ms) {
    if (!host || !host[0] || port <= 0) return INVALID_SOCKET;

    struct addrinfo hints;
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char portstr[16];
    _snprintf(portstr, sizeof(portstr), "%d", port);

    struct addrinfo* res = NULL;
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) return INVALID_SOCKET;

    SOCKET s = INVALID_SOCKET;
    for (struct addrinfo* ai = res; ai; ai = ai->ai_next) {
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        lms_set_nonblock(s);

        int rc = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (rc == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK) {
            closesocket(s);
            s = INVALID_SOCKET;
            continue;
        }
        if (rc == SOCKET_ERROR) {
            fd_set wf, ef;
            FD_ZERO(&wf); FD_SET(s, &wf);
            FD_ZERO(&ef); FD_SET(s, &ef);
            struct timeval tv;
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            int sr = select(0, NULL, &wf, &ef, &tv);
            if (sr <= 0 || FD_ISSET(s, &ef)) {
                closesocket(s);
                s = INVALID_SOCKET;
                continue;
            }
            int err = 0;
            int elen = (int)sizeof(err);
            if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &elen) != 0 || err != 0) {
                closesocket(s);
                s = INVALID_SOCKET;
                continue;
            }
        }
        break;
    }
    freeaddrinfo(res);
    return s;
}

int lms_send_buf(SOCKET s, lms_buf_t* b) {
    int sent_total = 0;
    while (sent_total < b->len) {
        int n = send(s, b->p + sent_total, b->len - sent_total, 0);
        if (n == SOCKET_ERROR) {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break;
            return -1;
        }
        if (n <= 0) return -1;
        sent_total += n;
    }
    if (sent_total > 0) lms_buf_consume(b, sent_total);
    return b->len == 0 ? 1 : 0;
}

int lms_recv_buf(SOCKET s, lms_buf_t* b) {
    char tmp[4096];
    int got = 0;
    for (;;) {
        int n = recv(s, tmp, (int)sizeof(tmp), 0);
        if (n == 0) return -1;
        if (n == SOCKET_ERROR) {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) break;
            return -1;
        }
        if (!lms_buf_append(b, tmp, n)) return -1;
        got += n;
        if (b->len > LMS_MAX_FRAME * 2) return -1;  /* 对端不按协议发，直接断开 */
        if (n < (int)sizeof(tmp)) break;
    }
    return got > 0 ? 1 : 0;
}

bool lms_socket_error(SOCKET s) {
    if (s == INVALID_SOCKET) return true;
    char c;
    int n = recv(s, &c, 1, MSG_PEEK);
    if (n == 0) return true;
    if (n == SOCKET_ERROR) {
        int e = WSAGetLastError();
        return e != WSAEWOULDBLOCK;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* base64                                                              */
/* ------------------------------------------------------------------ */

static const char B64TAB[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char* lms_b64_encode(const unsigned char* in, int n) {
    if (!in || n <= 0) return NULL;
    int outLen = ((n + 2) / 3) * 4;
    char* out = (char*)malloc((size_t)outLen + 1);
    if (!out) return NULL;

    int o = 0;
    for (int i = 0; i < n; i += 3) {
        unsigned v = (unsigned)in[i] << 16;
        if (i + 1 < n) v |= (unsigned)in[i + 1] << 8;
        if (i + 2 < n) v |= (unsigned)in[i + 2];

        out[o++] = B64TAB[(v >> 18) & 0x3F];
        out[o++] = B64TAB[(v >> 12) & 0x3F];
        out[o++] = (i + 1 < n) ? B64TAB[(v >> 6) & 0x3F] : '=';
        out[o++] = (i + 2 < n) ? B64TAB[v & 0x3F] : '=';
    }
    out[o] = '\0';
    return out;
}

int lms_b64_decode(const char* in, unsigned char* out, int cap) {
    if (!in || !out || cap <= 0) return -1;

    unsigned v = 0;
    int bits = 0, o = 0;
    for (const char* p = in; *p; p++) {
        char c = *p;
        int d;
        if (c >= 'A' && c <= 'Z')      d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '+')             d = 62;
        else if (c == '/')             d = 63;
        else if (c == '=')             break;
        else if (c == '\r' || c == '\n') continue;
        else return -1;                /* 非法字符：整块作废，不猜 */

        v = (v << 6) | (unsigned)d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap) return -1;
            out[o++] = (unsigned char)((v >> bits) & 0xFF);
        }
    }
    return o;
}

void lms_hex_encode(const unsigned char* in, int n, char* out) {
    static const char* H = "0123456789abcdef";
    if (!out) return;
    out[0] = '\0';
    if (!in || n <= 0) return;
    for (int i = 0; i < n; i++) {
        out[i * 2]     = H[(in[i] >> 4) & 0xF];
        out[i * 2 + 1] = H[in[i] & 0xF];
    }
    out[n * 2] = '\0';
}

bool lms_derive_key(const char* token, const char* label, unsigned char out32[32]) {
    if (!token || !token[0] || !label || !out32) return false;
    return util_hmac_sha256((const unsigned char*)token, (int)strlen(token),
                            (const unsigned char*)label, (int)strlen(label), out32);
}

bool lms_hmac_hex(const unsigned char* key32, const char* data, char* hex, int cap) {
    if (hex && cap > 0) hex[0] = '\0';
    if (!key32 || !data || !hex || cap < 65) return false;
    unsigned char mac[32];
    if (!util_hmac_sha256(key32, 32, (const unsigned char*)data,
                          (int)strlen(data), mac)) return false;
    lms_hex_encode(mac, 32, hex);
    return true;
}
