#ifndef LMS_NET_H
#define LMS_NET_H

#include <winsock2.h>
#include <windows.h>
#include <stdbool.h>
#include "lms_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 可增长字节缓冲 ----
   收/发都用它：TCP 是字节流，一次 recv 不保证拿到完整帧，必须自己攒。 */
typedef struct {
    char* p;
    int   len;
    int   cap;
} lms_buf_t;

void lms_buf_init(lms_buf_t* b);
void lms_buf_free(lms_buf_t* b);
void lms_buf_clear(lms_buf_t* b);
bool lms_buf_reserve(lms_buf_t* b, int need);
bool lms_buf_append(lms_buf_t* b, const void* p, int n);
bool lms_buf_appendf(lms_buf_t* b, const char* fmt, ...);
void lms_buf_consume(lms_buf_t* b, int n);

/* ---- 帧 ----
   4 字节大端长度 + payload。push 一次写完整帧；pop 从缓冲头取一帧。 */
bool lms_frame_push(lms_buf_t* out, const char* payload, int len);
/* 1 = 取到一帧；0 = 还不够；-1 = 长度非法或输出缓冲太小 */
int  lms_frame_pop(lms_buf_t* in, char* out, int cap);

/* ---- 单条消息（TYPE + key=value 行）---- */
typedef struct {
    lms_buf_t b;
} lms_msg_t;

void lms_msg_init(lms_msg_t* m, const char* type);
void lms_msg_add(lms_msg_t* m, const char* key, const char* val);
void lms_msg_add_int(lms_msg_t* m, const char* key, long long v);
void lms_msg_free(lms_msg_t* m);

const char* lms_msg_type(const char* payload);
bool lms_msg_get(const char* payload, const char* key, char* out, int cap);
int  lms_msg_get_int(const char* payload, const char* key, int def);

/* 值里的 \、\n、\r 需要转义，否则会破坏按行解析 */
void lms_escape(const char* in, char* out, int cap);
void lms_unescape(const char* in, char* out, int cap);

/* base64：更新包必须走文本帧（协议是 key=value 行），二进制只能编码。
   编码返回 malloc 的字符串，调用方 free；失败返回 NULL。
   解码返回字节数，-1 表示输入非法或输出缓冲不足（不做宽容解码，
   坏包不能被"修"成看似合法的数据）。 */
char* lms_b64_encode(const unsigned char* in, int n);
int   lms_b64_decode(const char* in, unsigned char* out, int cap);

/* 十六进制小写编码（nonce 用）。out 至少 2*n+1 字节。 */
void lms_hex_encode(const unsigned char* in, int n, char* out);

/* 从共享密钥派生子密钥：HMAC-SHA256(token, label)。两端各算一次即可，
   token 原文不直接作 HMAC key 也避免不同用途共用一个密钥面。 */
bool lms_derive_key(const char* token, const char* label, unsigned char out32[32]);

/* HMAC-SHA256(key32, data 文本) 的十六进制（64 字 + NUL）。cap 至少 65。 */
bool lms_hmac_hex(const unsigned char* key32, const char* data, char* hex, int cap);

/* ---- socket ---- */
bool   lms_set_nonblock(SOCKET s);
SOCKET lms_connect(const char* host, int port, int timeout_ms);
/* 1 = 已全部写出；0 = 还有剩余（对端缓冲满）；-1 = 连接坏了 */
int    lms_send_buf(SOCKET s, lms_buf_t* b);
/* 1 = 读到了数据；0 = 暂无；-1 = 对端关闭或出错 */
int    lms_recv_buf(SOCKET s, lms_buf_t* b);
bool   lms_socket_error(SOCKET s);

#ifdef __cplusplus
}
#endif

#endif /* LMS_NET_H */
