/* raw deflate 解压器。
 *
 * 算法照 puff（zlib 作者 Mark Adler 的参考实现，public domain）重写：
 * 规范霍夫曼、逐位解码，速度不是它的强项，但代码小、没有表驱动的
 * 初始化开销，也完全不依赖第三方库——这个项目要求单 exe、零依赖。
 * 解一张几千行的名单表（几十 KB）在毫秒级，够用。 */

#include <stdlib.h>
#include <string.h>

#include "lms_inflate.h"

#define MAXBITS   15
#define MAXLCODES 286
#define MAXDCODES 30
#define MAXCODES  (MAXLCODES + MAXDCODES)
#define FIXLCODES 288

#define INIT_OUT (64 * 1024)

typedef struct {
    short count[MAXBITS + 1];
    short symbol[FIXLCODES];
} huff_t;

typedef struct {
    const unsigned char* in;
    int inlen;
    int incnt;

    unsigned bitbuf;
    int bitcnt;

    unsigned char* out;
    int outlen;
    int outcap;
    int limit;
} inf_t;

/* ---- 输出缓冲（按需增长，受 limit 约束） ---- */

static int inf_reserve(inf_t* s, int need) {
    if (need <= s->outcap) return 0;
    int cap = s->outcap ? s->outcap : INIT_OUT;
    while (cap < need) {
        if (cap > s->limit / 2) { cap = s->limit; break; }
        cap *= 2;
    }
    if (cap < need) return -1;
    unsigned char* p = (unsigned char*)realloc(s->out, (size_t)cap + 1);
    if (!p) return -1;
    s->out = p;
    s->outcap = cap;
    return 0;
}

static int inf_put(inf_t* s, unsigned char c) {
    if (s->outlen >= s->outcap && inf_reserve(s, s->outlen + 1)) return -1;
    s->out[s->outlen++] = c;
    return 0;
}

/* ---- 位与霍夫曼 ---- */

static int inf_bits(inf_t* s, int need) {
    unsigned val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->incnt >= s->inlen) return -1;
        val |= (unsigned)s->in[s->incnt++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = val >> need;
    s->bitcnt -= need;
    return (int)(val & ((1u << need) - 1u));
}

static int inf_decode(inf_t* s, const huff_t* h) {
    int len, code = 0, first = 0, index = 0;
    for (len = 1; len <= MAXBITS; len++) {
        int b = inf_bits(s, 1);
        if (b < 0) return -1;
        code |= b;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

/* 返回 0 表示完整码，>0 表示不完整（还剩几个空位），<0 表示超订 */
static int inf_construct(huff_t* h, const short* length, int n) {
    int symbol, len, left;
    short offs[MAXBITS + 1];

    for (len = 0; len <= MAXBITS; len++) h->count[len] = 0;
    for (symbol = 0; symbol < n; symbol++) h->count[length[symbol]]++;
    if (h->count[0] == n) return 0;

    left = 1;
    for (len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return left;
    }

    offs[1] = 0;
    for (len = 1; len < MAXBITS; len++) offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (symbol = 0; symbol < n; symbol++) {
        if (length[symbol] != 0)
            h->symbol[offs[length[symbol]]++] = (short)symbol;
    }
    return left;
}

/* ---- 块类型 ---- */

static const short lbase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const short lext[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const short dbase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const short dext[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

static int inf_codes(inf_t* s, const huff_t* lencode, const huff_t* distcode) {
    for (;;) {
        int symbol = inf_decode(s, lencode);
        if (symbol < 0) return -1;
        if (symbol < 256) {
            if (inf_put(s, (unsigned char)symbol)) return -1;
            continue;
        }
        if (symbol == 256) return 0;

        symbol -= 257;
        if (symbol >= 29) return -1;
        int extra = inf_bits(s, lext[symbol]);
        if (extra < 0) return -1;
        int len = lbase[symbol] + extra;

        int dsym = inf_decode(s, distcode);
        if (dsym < 0 || dsym >= 30) return -1;
        int dextra = inf_bits(s, dext[dsym]);
        if (dextra < 0) return -1;
        int dist = dbase[dsym] + dextra;

        if (dist < 1 || dist > s->outlen) return -1;
        if (inf_reserve(s, s->outlen + len)) return -1;
        for (int i = 0; i < len; i++) {
            s->out[s->outlen] = s->out[s->outlen - dist];
            s->outlen++;
        }
    }
}

static int inf_stored(inf_t* s) {
    s->bitbuf = 0;
    s->bitcnt = 0;
    if (s->incnt + 4 > s->inlen) return -1;
    unsigned len  = (unsigned)s->in[s->incnt] | ((unsigned)s->in[s->incnt + 1] << 8);
    unsigned nlen = (unsigned)s->in[s->incnt + 2] | ((unsigned)s->in[s->incnt + 3] << 8);
    s->incnt += 4;
    if (len != (~nlen & 0xffffu)) return -1;
    if (s->incnt + (int)len > s->inlen) return -1;
    if (inf_reserve(s, s->outlen + (int)len)) return -1;
    memcpy(s->out + s->outlen, s->in + s->incnt, len);
    s->outlen += (int)len;
    s->incnt += (int)len;
    return 0;
}

static int inf_fixed(inf_t* s) {
    short lengths[FIXLCODES];
    huff_t lencode, distcode;
    int symbol;

    for (symbol = 0; symbol < 144; symbol++) lengths[symbol] = 8;
    for (; symbol < 256; symbol++) lengths[symbol] = 9;
    for (; symbol < 280; symbol++) lengths[symbol] = 7;
    for (; symbol < FIXLCODES; symbol++) lengths[symbol] = 8;
    inf_construct(&lencode, lengths, FIXLCODES);

    for (symbol = 0; symbol < MAXDCODES; symbol++) lengths[symbol] = 5;
    inf_construct(&distcode, lengths, MAXDCODES);

    return inf_codes(s, &lencode, &distcode);
}

static int inf_dynamic(inf_t* s) {
    static const short order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };
    short lengths[MAXCODES];
    huff_t lencode, distcode;
    int nlen, ndist, ncode, index, err;

    nlen = inf_bits(s, 5);
    if (nlen < 0) return -1;
    nlen += 257;
    ndist = inf_bits(s, 5);
    if (ndist < 0) return -1;
    ndist += 1;
    ncode = inf_bits(s, 4);
    if (ncode < 0) return -1;
    ncode += 4;
    if (nlen > MAXLCODES || ndist > MAXDCODES) return -1;

    for (index = 0; index < ncode; index++) {
        int b = inf_bits(s, 3);
        if (b < 0) return -1;
        lengths[order[index]] = (short)b;
    }
    for (; index < 19; index++) lengths[order[index]] = 0;

    err = inf_construct(&lencode, lengths, 19);
    if (err != 0) return -1;

    index = 0;
    while (index < nlen + ndist) {
        int symbol = inf_decode(s, &lencode);
        if (symbol < 0) return -1;
        if (symbol < 16) {
            lengths[index++] = (short)symbol;
            continue;
        }
        int len = 0;
        if (symbol == 16) {
            if (index == 0) return -1;
            len = lengths[index - 1];
            symbol = inf_bits(s, 2);
            if (symbol < 0) return -1;
            symbol += 3;
        } else if (symbol == 17) {
            symbol = inf_bits(s, 3);
            if (symbol < 0) return -1;
            symbol += 3;
        } else {
            symbol = inf_bits(s, 7);
            if (symbol < 0) return -1;
            symbol += 11;
        }
        if (index + symbol > nlen + ndist) return -1;
        while (symbol--) lengths[index++] = (short)len;
    }

    if (lengths[256] == 0) return -1;
    err = inf_construct(&lencode, lengths, nlen);
    if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) return -1;
    err = inf_construct(&distcode, lengths + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) return -1;

    return inf_codes(s, &lencode, &distcode);
}

int lms_inflate(const unsigned char* in, int inlen, unsigned char** out, int cap) {
    if (out) *out = NULL;
    if (!in || inlen <= 0 || !out || cap <= 0) return -1;

    inf_t s;
    memset(&s, 0, sizeof(s));
    s.in = in;
    s.inlen = inlen;
    s.limit = cap;
    if (inf_reserve(&s, 4096)) return -1;

    int err = 0;
    int last = 0;
    do {
        last = inf_bits(&s, 1);
        if (last < 0) { err = -1; break; }
        int type = inf_bits(&s, 2);
        if (type < 0) { err = -1; break; }
        if (type == 0) err = inf_stored(&s);
        else if (type == 1) err = inf_fixed(&s);
        else if (type == 2) err = inf_dynamic(&s);
        else err = -1;
        if (err) break;
    } while (!last);

    if (err) {
        free(s.out);
        return -1;
    }

    unsigned char* p = (unsigned char*)realloc(s.out, (size_t)s.outlen + 1);
    if (!p) { free(s.out); return -1; }
    p[s.outlen] = 0;
    *out = p;
    return s.outlen;
}
