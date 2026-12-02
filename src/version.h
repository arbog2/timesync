#ifndef VERSION_H
#define VERSION_H

/* 版本号唯一来源。
   resource.rc 用它生成 VERSIONINFO，代码里再读自身 exe 的 FileVersion 做比较。
   两边必须同源，所以不要在任何地方硬编码版本字符串。

   改版本只动这四个数字：发布 1.1 就把 MINOR 改成 1。
   四段都参与比较：学生端的 build 与更新包的 build 比大小，相同视为"已是最新"。 */

#define APP_VER_MAJOR  1
#define APP_VER_MINOR  0
#define APP_VER_PATCH  13
#define APP_VER_BUILD  0

/* 给 rc 用的四段整数（FILEVERSION 语法要求逗号分隔） */
#define APP_VER_NUM    APP_VER_MAJOR, APP_VER_MINOR, APP_VER_PATCH, APP_VER_BUILD

/* 给人看 / 给协议用的字符串。改上面四个数字时这里要一起改——
   rc 的预处理器做不了数字转字符串，只能手动同步。 */
#define APP_VER_STR    "1.0.13.0"

#endif /* VERSION_H */
