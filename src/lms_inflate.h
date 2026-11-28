#ifndef LMS_INFLATE_H
#define LMS_INFLATE_H

#ifdef __cplusplus
extern "C" {
#endif

/* 解压一段 raw deflate 流（zip 条目 method=8 的那种，前面没有 zlib 头）。
   成功返回解压后字节数，*out 为 malloc 出来的缓冲区（末尾补 0，方便直接
   当文本用），调用方 free；失败返回 -1。
   cap 是解压上限：坏包/压缩炸弹不能把教师端内存吃光。 */
int lms_inflate(const unsigned char* in, int inlen, unsigned char** out, int cap);

#ifdef __cplusplus
}
#endif

#endif /* LMS_INFLATE_H */
