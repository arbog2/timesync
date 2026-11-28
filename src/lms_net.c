#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

#include "lms_net.h"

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
    for (const char* p = in ? in : ""; *p && o < cap - 1; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n') out[o++] = '\n';
            else if (*p == 'r') out[o++] = '\r';
            else out[o++] = *p;
        } else {
            out[o++] = *p;
        }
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

void lms_msg_add(lms_msg_t* m, const char* key, const char* val) {
    char esc[LMS_MAX_UI_DATA];
    lms_escape(val, esc, sizeof(esc));
    lms_buf_append(&m->b, key, (int)strlen(key));
    lms_buf_append(&m->b, "=", 1);
    lms_buf_append(&m->b, esc, (int)strlen(esc));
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
            char raw[LMS_MAX_UI_DATA];
            int vlen = len - (int)klen - 1;
            if (vlen >= (int)sizeof(raw)) vlen = (int)sizeof(raw) - 1;
            memcpy(raw, line + klen + 1, (size_t)vlen);
            raw[vlen] = '\0';
            lms_unescape(raw, out, cap);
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
    return atoi(tmp);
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
