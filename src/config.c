#include "config.h"
#include "util.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdlib.h>

void config_init_defaults(config_t* c) {
    memset(c, 0, sizeof(*c));
    strcpy(c->server, "127.0.0.1");
    c->port            = 123;
    c->interval_minutes = 60;
    c->retry_seconds   = 10;
    c->timeout_ms      = 3000;
    c->max_offset_ms   = 5000;
    c->min_offset_ms   = 200;
    c->force_enabled   = true;
    c->force_flag      = true;
    c->service_enabled = false;
    c->sync_on_start   = true;
    c->allow_large_offset = true; /* default: allow year-scale jumps (forced sync) */
    c->log_enabled     = true;
    c->log_level       = LOG_LEVEL_INFO;
    strcpy(c->log_file, "C:\\ProgramData\\LANTimeSync\\time_sync.log");

    /* 桌面水印默认开启：这个功能的用途就是"装完就有"，学生一登录就能看到
       自己机器的名字，不需要老师逐台去开。不想用的人可以在界面上取消勾选，
       或把 [watermark] enabled 改成 false。 */
    c->watermark_enabled    = true;
    c->watermark_text[0]    = '\0';   /* 空 = 用本机机器名 */
    c->watermark_size       = 0;      /* 0 = 按屏幕高度自动 */
    c->watermark_opacity    = 210;    /* 约 82%：够醒目，又不糊住桌面 */
    c->watermark_background = 0;      /* 纯黄字，不加底衬 */
    /* 贴桌面而不是置顶：置顶会盖在打开的软件上挡视线，
       而水印的用途只是"让人知道自己在哪台机器上"。 */
    c->watermark_on_top     = false;

    /* 网络防护默认全关。它写的是 HKLM 系统策略，
       默认打开等于"装个时钟同步顺手改了机器的网络行为"，不合适。 */
    c->netlock_enabled       = false;
    c->netlock_block_ui      = true;   /* 一旦启用，默认就锁面板 */
    c->netlock_hide_settings = false;  /* 默认不动 Win10 设置页，少改一处系统 */
    c->netlock_reenable      = true;
    c->netlock_restore_cfg   = false;  /* 还原 IP 会抢 DHCP 续租，默认关 */

    /* 机房管理：默认学生端。教师机地址留空，未配置时学生端只记日志、
       不会反复拨号刷屏；教师在界面里填上后重启即可。 */
    c->role = ROLE_STUDENT;
    c->link.host[0] = '\0';
    c->link.port = 8900;
    c->link.token[0] = '\0';
    c->link.hb_sec = 10;
    c->guard.enabled = false;
    c->guard.interval_ms = 1500;
    c->guard.keep_n = 0;
    c->guard.block_n = 0;
}

/* remove whitespace from both ends of s in place */
static void trim(char* s) {
    char* p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

/* strip trailing ; or # comment outside quotes (keeps ; inside "..." or '...') */
static void strip_inline_comment(char* s) {
    bool in_s = false, in_d = false;
    for (char* p = s; *p; p++) {
        if (!in_s && !in_d && (*p == ';' || *p == '#')) { *p = '\0'; return; }
        else if (*p == '"' && !in_s) in_d = !in_d;
        else if (*p == '\'' && !in_d) in_s = !in_s;
    }
}

/* parse "x=y" with optional surrounding spaces; returns 1 if ok */
static bool parse_kv(const char* line, char* key, size_t kc, char* val, size_t vc) {
    const char* eq = strchr(line, '=');
    if (!eq) return false;
    size_t kl = (size_t)(eq - line);
    if (kl == 0 || kl >= kc) return false;
    memcpy(key, line, kl);
    key[kl] = '\0';
    trim(key);
    strncpy(val, eq + 1, vc);
    val[vc - 1] = '\0';
    trim(val);
    strip_inline_comment(val);
    trim(val);
    /* strip surrounding quotes if present */
    size_t vl = strlen(val);
    if (vl >= 2 && ((val[0] == '"' && val[vl - 1] == '"') ||
                    (val[0] == '\'' && val[vl - 1] == '\''))) {
        memmove(val, val + 1, vl - 2);
        val[vl - 2] = '\0';
    }
    return key[0] != '\0';
}

/* set integer field. strtol 会吃掉前导数字并把 end 指向首个非数字字符，
   所以 "60s" / "2000ms" 这类带单位后缀的值会被解析成 60 / 2000，
   后缀被静默忽略（不会报错，也不会保留）。
   各键的合法区间在这里就地钳制，越界的值一律丢弃、保留原值。 */
static void set_int(int* dst, const char* val, const char* key) {
    char* end;
    long v = strtol(val, &end, 10);
    if (end == val) return; /* not a number */
    if (_stricmp(key, "interval_minutes") == 0) {
        if (v > 0 && v <= 24 * 60) *dst = (int)v;
    } else if (_stricmp(key, "retry_seconds") == 0) {
        if (v >= 1 && v <= 3600) *dst = (int)v;
    } else if (_stricmp(key, "timeout_ms") == 0) {
        if (v >= 100 && v <= 10000) *dst = (int)v;
    } else if (_stricmp(key, "max_offset_ms") == 0) {
        if (v >= 0) *dst = (int)v;
    } else if (_stricmp(key, "min_offset_ms") == 0) {
        if (v >= 0) *dst = (int)v;
    } else if (_stricmp(key, "port") == 0) {
        if (v >= 1 && v <= 65535) *dst = (int)v;
    } else if (_stricmp(key, "watermark_size") == 0) {
        /* 0 表示自动；上限 400 像素，再大就不是水印而是横幅了 */
        if (v >= 0 && v <= 400) *dst = (int)v;
    } else if (_stricmp(key, "watermark_opacity") == 0 ||
               _stricmp(key, "watermark_background") == 0) {
        if (v >= 0 && v <= 255) *dst = (int)v;
    } else if (_stricmp(key, "heartbeat") == 0) {
        if (v >= 1 && v <= 3600) *dst = (int)v;
    } else if (_stricmp(key, "interval_ms") == 0) {
        if (v >= 500 && v <= 60000) *dst = (int)v;
    } else {
        /* generic untyped */
        *dst = (int)v;
    }
}

static void set_bool(bool* dst, const char* val) {
    if (_stricmp(val, "true") == 0 || strcmp(val, "1") == 0)
        *dst = true;
    else if (_stricmp(val, "false") == 0 || strcmp(val, "0") == 0)
        *dst = false;
}

bool config_write_default(const char* path, app_role_t role) {
    if (!path || !path[0]) return false;
    FILE* f = fopen(path, "w");
    if (!f) return false;

    const char* mode    = (role == ROLE_TEACHER) ? "teacher" : "student";
    const char* teacher = (role == ROLE_TEACHER) ? "" : "192.168.1.100";
    const char* server  = (role == ROLE_TEACHER) ? "127.0.0.1" : "192.168.1.100";
    const char* logname = (role == ROLE_TEACHER) ? "teacher.log" : "student.log";

    fprintf(f,
        "; LAN Time Sync - %s\n"
        "; 首次运行自动生成；改完保存即可，界面「应用并保存」也会写回这里。\n"
        "\n"
        "[role]\n"
        "mode = %s\n"
        "\n"
        "[link]\n"
        "teacher = \"%s\"      ; 学生端要连的教师机；教师端忽略\n"
        "port = 8900\n"
        "token = \"\"           ; 两端一致；留空 = 不校验\n"
        "heartbeat = 10\n"
        "\n"
        "[server]\n"
        "address = \"%s\"\n"
        "port = 123\n"
        "\n"
        "[sync]\n"
        "interval_minutes = 60\n"
        "retry_seconds = 10\n"
        "timeout_ms = 3000\n"
        "max_offset_ms = 5000\n"
        "min_offset_ms = 200\n"
        "force_enabled = true\n"
        "force_flag = true\n"
        "sync_on_start = true\n"
        "allow_large_offset = true\n"
        "\n"
        "[service]\n"
        "enabled = false\n"
        "\n"
        "[log]\n"
        "file_enabled = true\n"
        "file_path = \"C:\\ProgramData\\LANTimeSync\\%s\"\n"
        "level = \"info\"\n"
        "\n"
        "[watermark]\n"
        "enabled = true\n"
        "text = \"\"\n"
        "size = 0\n"
        "opacity = 210\n"
        "background = 0\n"
        "layer = \"desktop\"\n"
        "\n"
        "[netlock]\n"
        "enabled = false\n"
        "block_ui = true\n"
        "hide_settings = false\n"
        "reenable_adapter = true\n"
        "restore_config = false\n"
        "\n"
        "[guard]\n"
        "enabled = false\n"
        "interval_ms = 1500\n",
        mode, mode, teacher, server, logname);

    bool ok = (fclose(f) == 0);
    return ok;
}

void config_write_sample(const char* path) {
    config_write_default(path, ROLE_STUDENT);
}

bool config_resolve_local(const char* fileName, app_role_t role,
                          char* out, size_t cap, bool* created) {
    if (created) *created = false;
    if (!out || cap == 0 || !fileName || !fileName[0]) return false;
    out[0] = '\0';

    char exe[MAX_PATH] = "";
    DWORD n = GetModuleFileNameA(NULL, exe, sizeof(exe));
    if (n == 0 || n >= sizeof(exe)) return false;

    char* slash = strrchr(exe, '\\');
    if (slash) *slash = '\0';
    else strcpy(exe, ".");

    _snprintf(out, cap, "%s\\%s", exe, fileName);
    out[cap - 1] = '\0';

    if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES)
        return true;

    /* 只在 exe 同目录创建；写不进去（只读目录）就返回 false，
       调用方用默认值跑，并把路径记进日志。 */
    if (!config_write_default(out, role)) {
        LOG_WARN("cannot create config next to exe: %s", out);
        return false;
    }
    if (created) *created = true;
    LOG_INFO("created default config: %s", out);
    return true;
}

bool config_load(config_t* c, const char* path) {
    config_init_defaults(c);
    FILE* f = fopen(path, "r");
    if (!f) return false; /* absent -> defaults */

    char section[64] = { 0 };
    char line[1024];
    bool firstLine = true;
    while (fgets(line, sizeof(line), f)) {
        /* strip CR/LF */
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';

        /* 首行可能是 UTF-8 BOM（记事本"另存为 UTF-8"会写入 EF BB BF）。
           不去掉的话，第一行会变成 "\xEF\xBB\xBF[server]"，
           既匹配不上 '[' 开头的段头判断，也解析不出键值，
           结果 [server] 段被整体丢弃、服务器地址静默回退为 127.0.0.1。 */
        char* t = line;
        if (firstLine) {
            firstLine = false;
            if ((unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB &&
                (unsigned char)t[2] == 0xBF)
                t += 3;
        }

        while (*t && isspace((unsigned char)*t)) t++;
        if (*t == '\0' || *t == '#' || *t == ';') continue;

        if (*t == '[') {
            char* end = strchr(t, ']');
            if (end) {
                *end = '\0';
                trim(t + 1);
                strncpy(section, t + 1, sizeof(section) - 1);
                section[sizeof(section) - 1] = '\0';
            }
            continue;
        }

        char key[64], val[512];
        if (!parse_kv(t, key, sizeof(key), val, sizeof(val))) continue;

        if (_stricmp(section, "server") == 0) {
            if (_stricmp(key, "address") == 0) {
                strncpy(c->server, val, sizeof(c->server) - 1);
                c->server[sizeof(c->server) - 1] = '\0';
            } else if (_stricmp(key, "port") == 0) {
                set_int(&c->port, val, key);
            }
        } else if (_stricmp(section, "sync") == 0) {
            if (_stricmp(key, "interval_minutes") == 0)
                set_int(&c->interval_minutes, val, key);
            else if (_stricmp(key, "retry_seconds") == 0)
                set_int(&c->retry_seconds, val, key);
            else if (_stricmp(key, "timeout_ms") == 0)
                set_int(&c->timeout_ms, val, key);
            else if (_stricmp(key, "max_offset_ms") == 0)
                set_int(&c->max_offset_ms, val, key);
            else if (_stricmp(key, "min_offset_ms") == 0)
                set_int(&c->min_offset_ms, val, key);
            else if (_stricmp(key, "force_enabled") == 0)
                set_bool(&c->force_enabled, val);
            else if (_stricmp(key, "force_flag") == 0)
                set_bool(&c->force_flag, val);
            else if (_stricmp(key, "sync_on_start") == 0)
                set_bool(&c->sync_on_start, val);
            else if (_stricmp(key, "allow_large_offset") == 0)
                set_bool(&c->allow_large_offset, val);
        } else if (_stricmp(section, "service") == 0) {
            if (_stricmp(key, "enabled") == 0)
                set_bool(&c->service_enabled, val);
        } else if (_stricmp(section, "log") == 0) {
            if (_stricmp(key, "file_enabled") == 0)
                set_bool(&c->log_enabled, val);
            else if (_stricmp(key, "file_path") == 0) {
                strncpy(c->log_file, val, sizeof(c->log_file) - 1);
                c->log_file[sizeof(c->log_file) - 1] = '\0';
            } else if (_stricmp(key, "level") == 0) {
                if (_stricmp(val, "debug") == 0)      c->log_level = LOG_LEVEL_DEBUG;
                else if (_stricmp(val, "info") == 0)  c->log_level = LOG_LEVEL_INFO;
                else if (_stricmp(val, "warn") == 0)  c->log_level = LOG_LEVEL_WARN;
                else if (_stricmp(val, "error") == 0) c->log_level = LOG_LEVEL_ERROR;
            }
        } else if (_stricmp(section, "watermark") == 0) {
            if (_stricmp(key, "enabled") == 0)
                set_bool(&c->watermark_enabled, val);
            else if (_stricmp(key, "text") == 0) {
                strncpy(c->watermark_text, val, sizeof(c->watermark_text) - 1);
                c->watermark_text[sizeof(c->watermark_text) - 1] = '\0';
            }
            else if (_stricmp(key, "size") == 0)
                set_int(&c->watermark_size, val, "watermark_size");
            else if (_stricmp(key, "opacity") == 0)
                set_int(&c->watermark_opacity, val, "watermark_opacity");
            else if (_stricmp(key, "background") == 0)
                set_int(&c->watermark_background, val, "watermark_background");
            else if (_stricmp(key, "layer") == 0) {
                /* desktop（默认）贴桌面；top 永远置顶。
                   认不出的值保持默认，不猜。 */
                if (_stricmp(val, "desktop") == 0)      c->watermark_on_top = false;
                else if (_stricmp(val, "top") == 0)     c->watermark_on_top = true;
            }
        } else if (_stricmp(section, "netlock") == 0) {
            if (_stricmp(key, "enabled") == 0)
                set_bool(&c->netlock_enabled, val);
            else if (_stricmp(key, "block_ui") == 0)
                set_bool(&c->netlock_block_ui, val);
            else if (_stricmp(key, "hide_settings") == 0)
                set_bool(&c->netlock_hide_settings, val);
            else if (_stricmp(key, "reenable_adapter") == 0)
                set_bool(&c->netlock_reenable, val);
            else if (_stricmp(key, "restore_config") == 0)
                set_bool(&c->netlock_restore_cfg, val);
        } else if (_stricmp(section, "role") == 0) {
            if (_stricmp(key, "mode") == 0) {
                if (_stricmp(val, "teacher") == 0)      c->role = ROLE_TEACHER;
                else if (_stricmp(val, "student") == 0) c->role = ROLE_STUDENT;
            }
        } else if (_stricmp(section, "link") == 0) {
            if (_stricmp(key, "teacher") == 0 || _stricmp(key, "address") == 0) {
                strncpy(c->link.host, val, sizeof(c->link.host) - 1);
                c->link.host[sizeof(c->link.host) - 1] = '\0';
            } else if (_stricmp(key, "port") == 0) {
                set_int(&c->link.port, val, key);
            } else if (_stricmp(key, "token") == 0) {
                strncpy(c->link.token, val, sizeof(c->link.token) - 1);
                c->link.token[sizeof(c->link.token) - 1] = '\0';
            } else if (_stricmp(key, "heartbeat") == 0) {
                set_int(&c->link.hb_sec, val, key);
            }
        } else if (_stricmp(section, "guard") == 0) {
            if (_stricmp(key, "enabled") == 0) {
                set_bool(&c->guard.enabled, val);
            } else if (_stricmp(key, "interval_ms") == 0) {
                set_int(&c->guard.interval_ms, val, key);
            } else if (strncmp(key, "keep", 4) == 0 && isdigit((unsigned char)key[4])) {
                int idx = atoi(key + 4) - 1;
                if (idx >= 0 && idx < (int)(sizeof(c->guard.keep) / sizeof(c->guard.keep[0]))) {
                    strncpy(c->guard.keep[idx], val, sizeof(c->guard.keep[0]) - 1);
                    c->guard.keep[idx][sizeof(c->guard.keep[0]) - 1] = '\0';
                    if (idx + 1 > c->guard.keep_n) c->guard.keep_n = idx + 1;
                }
            } else if (strncmp(key, "block", 5) == 0 && isdigit((unsigned char)key[5])) {
                int idx = atoi(key + 5) - 1;
                if (idx >= 0 && idx < (int)(sizeof(c->guard.block) / sizeof(c->guard.block[0]))) {
                    strncpy(c->guard.block[idx], val, sizeof(c->guard.block[0]) - 1);
                    c->guard.block[idx][sizeof(c->guard.block[0]) - 1] = '\0';
                    if (idx + 1 > c->guard.block_n) c->guard.block_n = idx + 1;
                }
            }
        }
        /* unknown sections/keys ignored */
    }
    fclose(f);
    return true;
}
