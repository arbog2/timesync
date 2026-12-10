#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "lms_scrrun.h"
#include "lms_net.h"
#include "lms_proto.h"
#include "util.h"

/* ============================================================
   路径校验
   ============================================================ */

static bool ext_is(const WCHAR* path, const WCHAR* ext) {
    size_t plen = wcslen(path), elen = wcslen(ext);
    if (plen <= elen) return false;
    return _wcsicmp(path + plen - elen, ext) == 0;
}

bool lms_scr_path_is_script(const WCHAR* path) {
    if (!path || !path[0]) return false;
    return ext_is(path, L".ps1") || ext_is(path, L".bat") || ext_is(path, L".cmd");
}

bool lms_scr_local_path_ok(const char* path, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!path || !path[0]) {
        if (err) _snprintf(err, errcap, "路径为空");
        return false;
    }
    size_t n = strlen(path);
    if (n >= 1000) {
        if (err) _snprintf(err, errcap, "路径过长");
        return false;
    }
    /* % 会在学生端被误当环境变量语义来源；引号/换行会破坏请求文件与命令行 */
    if (strchr(path, '%') || strchr(path, '"') ||
        strchr(path, '\n') || strchr(path, '\r')) {
        if (err) _snprintf(err, errcap, "路径不能包含 %%、引号或换行");
        return false;
    }
    /* 必须是盘符绝对路径 X:\ 或 X:/ —— UNC 与相对路径一律拒绝 */
    if (!((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) ||
        path[1] != ':' || (path[2] != '\\' && path[2] != '/')) {
        if (err) _snprintf(err, errcap, "必须是盘符绝对路径（如 C:\\scripts\\a.ps1）");
        return false;
    }
    WCHAR wpath[1024] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 1024) <= 0 ||
        !lms_scr_path_is_script(wpath)) {
        if (err) _snprintf(err, errcap, "只支持 .ps1 / .bat / .cmd 脚本");
        return false;
    }
    return true;
}

/* ============================================================
   输出处理：字节 → UTF-8 单行文本（换行转义为字面 \n）
   ============================================================ */

/* 管道读线程参数 */
typedef struct {
    HANDLE hpipe;
    char* buf;          /* 堆上字节缓冲（UTF-8 原始字节，先不转码） */
    int cap;            /* 缓冲容量 */
    volatile long len;  /* 已读字节数（上限 cap，超出继续排空丢弃） */
} pipe_reader_t;

static DWORD WINAPI pipe_reader_proc(LPVOID p) {
    pipe_reader_t* r = (pipe_reader_t*)p;
    char tmp[1024];
    DWORD got = 0;
    while (ReadFile(r->hpipe, tmp, sizeof(tmp), &got, NULL) && got > 0) {
        long cur = r->len;
        if (cur < r->cap) {
            int room = r->cap - cur;
            int take = (int)got < room ? (int)got : room;
            memcpy(r->buf + cur, tmp, (size_t)take);
            r->len = cur + take;
        }
        /* 超出容量的继续排空，否则子进程写满管道会卡死 */
    }
    return 0;
}

/* 字节缓冲转 UTF-8 单行：先按 UTF-8 严格解码，失败回退系统 ANSI。
   控制字符与换行统一转义：\r→空、\n→字面 \n、\t→空格、其它<0x20→空格。 */
static void bytes_to_oneline(const char* bytes, int nbytes, char* out, int cap) {
    out[0] = '\0';
    if (!bytes || nbytes <= 0 || cap <= 1) return;

    WCHAR wbuf[8192];
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, nbytes,
                                   wbuf, 8192);
    if (wlen <= 0) {
        wlen = MultiByteToWideChar(CP_ACP, 0, bytes, nbytes, wbuf, 8192);
    }
    if (wlen <= 0) return;

    /* 转回 UTF-8（用临时缓冲，GBK 字节转回来可能更长） */
    static __declspec(thread) char tmp[32768];
    char* dst = tmp;
    int dstcap = (int)sizeof(tmp);

    int pos = 0;
    for (int i = 0; i < wlen && pos < dstcap - 8; i++) {
        WCHAR c = wbuf[i];
        if (c == L'\r') continue;
        if (c == L'\n') {
            if (pos + 2 < dstcap - 8) { tmp[pos++] = '\\'; tmp[pos++] = 'n'; }
        } else if (c == L'\t' || c < 0x20) {
            tmp[pos++] = ' ';
        } else {
            char one[8] = "";
            const WCHAR ws[2] = { c, L'\0' };
            int k = WideCharToMultiByte(CP_UTF8, 0, ws, -1, one, 8, NULL, NULL);
            if (k > 0 && pos + k <= dstcap - 8) {
                memcpy(tmp + pos, one, (size_t)(k - 1));
                pos += k - 1;
            }
        }
    }
    tmp[pos] = '\0';

    /* 结尾空白剪掉 */
    while (pos > 0 && tmp[pos - 1] == ' ') tmp[--pos] = '\0';

    int outlen = pos;
    if (outlen >= cap) {
        /* 超长保留头部并标注截断（老师要的是原因与首行，尾部由退出码说明） */
        int keep = cap - 16;
        if (keep < 32) keep = cap - 32 > 0 ? cap - 32 : 0;
        memcpy(out, tmp, (size_t)keep);
        memcpy(out + keep, "...(已截断)", 16);
        out[keep + 15] = '\0';
        out[cap - 1] = '\0';
    } else {
        memcpy(out, tmp, (size_t)outlen + 1);
    }
}

/* ============================================================
   执行引擎
   ============================================================ */

bool lms_scrun_run_file(const WCHAR* script_path, const char* args_utf8,
                        int timeout_sec, lms_scr_run_t* out) {
    if (out) memset(out, 0, sizeof(*out));
    if (out) {
        _snprintf(out->state, sizeof(out->state), "failed");
        out->exit_code = -1;
    }
    if (!script_path || !script_path[0] || !lms_scr_path_is_script(script_path)) {
        if (out) _snprintf(out->reason, sizeof(out->reason), "脚本路径/扩展名无效");
        return false;
    }
    if (timeout_sec < 1) timeout_sec = 120;
    if (timeout_sec > 3600) timeout_sec = 3600;

    bool is_ps1 = ext_is(script_path, L".ps1");

    /* 解释器路径用 Sysnative 防 WOW64 重定向到 SysWOW64 */
    WCHAR interp[MAX_PATH * 2] = L"";
    if (is_ps1) {
        util_build_sys_bin_path(L"WindowsPowerShell\\v1.0\\powershell.exe",
                                interp, MAX_PATH * 2);
    } else {
        util_build_sys_bin_path(L"cmd.exe", interp, MAX_PATH * 2);
    }
    if (GetFileAttributesW(interp) == INVALID_FILE_ATTRIBUTES) {
        if (out) _snprintf(out->reason, sizeof(out->reason), "找不到解释器 %ls", interp);
        return false;
    }

    /* 工作目录 = 脚本所在目录（脚本相对路径都以此为基准） */
    WCHAR workdir[MAX_PATH * 2] = L"";
    {
        const WCHAR* slash = wcsrchr(script_path, L'\\');
        if (!slash) slash = wcsrchr(script_path, L'/');
        if (slash && slash != script_path) {
            size_t n = (size_t)(slash - script_path);
            if (n >= MAX_PATH * 2) n = MAX_PATH * 2 - 1;
            wcsncpy(workdir, script_path, n);
            workdir[n] = L'\0';
        }
    }

    /* 用户参数：UTF-8 → 宽字符，原样拼到命令行尾部（老师输入的是整段参数串） */
    WCHAR wargs[1024] = L"";
    if (args_utf8 && args_utf8[0]) {
        MultiByteToWideChar(CP_UTF8, 0, args_utf8, -1, wargs, 1024);
    }

    WCHAR cmdline[MAX_PATH * 4 + 4096] = L"";
    if (is_ps1) {
        _snwprintf(cmdline, MAX_PATH * 4 + 4096,
                   L"\"%s\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"%s\" %s",
                   interp, script_path, wargs);
    } else {
        _snwprintf(cmdline, MAX_PATH * 4 + 4096,
                   L"\"%s\" /d /c \"%s\" %s", interp, script_path, wargs);
    }
    cmdline[MAX_PATH * 4 + 4095] = L'\0';

    /* 管道：子进程 stdout+stderr 各一条，只让写端继承 */
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE rd_out = NULL, wr_out = NULL, rd_err = NULL, wr_err = NULL;
    if (!CreatePipe(&rd_out, &wr_out, &sa, 0) ||
        !CreatePipe(&rd_err, &wr_err, &sa, 0)) {
        if (out) _snprintf(out->reason, sizeof(out->reason), "创建管道失败");
        if (rd_out) CloseHandle(rd_out);
        if (wr_out) CloseHandle(wr_out);
        if (rd_err) CloseHandle(rd_err);
        if (wr_err) CloseHandle(wr_err);
        return false;
    }
    /* 父进程不需要写端，且读端必须不可继承，避免孙进程攥住写端导致读不完 */
    SetHandleInformation(rd_out, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(rd_err, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr_out;
    si.hStdError = wr_err;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    DWORD t0 = GetTickCount();
    BOOL created = CreateProcessW(interp,
                                  cmdline,
                                  NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW,
                                  NULL,
                                  workdir[0] ? workdir : NULL,
                                  &si, &pi);
    CloseHandle(wr_out);
    CloseHandle(wr_err);

    if (!created) {
        if (out) _snprintf(out->reason, sizeof(out->reason),
                           "启动解释器失败 (%lu)", GetLastError());
        CloseHandle(rd_out);
        CloseHandle(rd_err);
        return false;
    }

    /* Job Object：超时整树强杀，脚本的子进程残留一并回收 */
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jli;
        ZeroMemory(&jli, sizeof(jli));
        jli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                &jli, sizeof(jli));
        AssignProcessToJobObject(job, pi.hProcess);
    }

    /* 两个读线程（输出超 64KB 继续排空丢弃，防管道阻塞卡死子进程） */
    enum { PIPE_CAP = 65536 };
    pipe_reader_t rout = { rd_out, (char*)calloc(1, PIPE_CAP + 1), PIPE_CAP, 0 };
    pipe_reader_t rerr = { rd_err, (char*)calloc(1, PIPE_CAP + 1), PIPE_CAP, 0 };
    HANDLE th_out = CreateThread(NULL, 0, pipe_reader_proc, &rout, 0, NULL);
    HANDLE th_err = CreateThread(NULL, 0, pipe_reader_proc, &rerr, 0, NULL);

    /* 等待到超时 */
    bool timed_out = false;
    DWORD deadline_ms = (DWORD)timeout_sec * 1000u;
    for (;;) {
        DWORD w = WaitForSingleObject(pi.hProcess, 250);
        if (w == WAIT_OBJECT_0) break;
        if (GetTickCount() - t0 >= deadline_ms) {
            timed_out = true;
            if (job) TerminateJobObject(job, 1001);
            else TerminateProcess(pi.hProcess, 1001);
            WaitForSingleObject(pi.hProcess, 5000);
            break;
        }
    }

    DWORD exit_code = 1001;
    GetExitCodeProcess(pi.hProcess, &exit_code);

    /* 子进程退出后写端关闭，读线程会自然结束；给一点排空时间 */
    if (th_out) {
        WaitForSingleObject(th_out, 3000);
        CloseHandle(th_out);
    }
    if (th_err) {
        WaitForSingleObject(th_err, 3000);
        CloseHandle(th_err);
    }

    DWORD dur = GetTickCount() - t0;

    if (out) {
        out->timed_out = timed_out;
        out->dur_ms = dur;
        out->exit_code = (int)exit_code;
        bytes_to_oneline(rout.buf, (int)rout.len, out->out, sizeof(out->out));
        bytes_to_oneline(rerr.buf, (int)rerr.len, out->err, sizeof(out->err));
        if (timed_out) {
            _snprintf(out->state, sizeof(out->state), "timeout");
            _snprintf(out->reason, sizeof(out->reason),
                      "执行超过 %d 秒，已强制结束", timeout_sec);
        } else if (exit_code == 0) {
            _snprintf(out->state, sizeof(out->state), "done");
        } else {
            _snprintf(out->state, sizeof(out->state), "failed");
            _snprintf(out->reason, sizeof(out->reason), "退出码 %d", (int)exit_code);
            /* 失败时把 stderr 首行拼进 reason，教师端列表列直接看得到 */
            if (out->err[0]) {
                char first[96] = "";
                const char* nl = strstr(out->err, "\\n");
                size_t m = nl ? (size_t)(nl - out->err) : strlen(out->err);
                if (m >= sizeof(first)) m = sizeof(first) - 1;
                memcpy(first, out->err, m);
                first[m] = '\0';
                util_utf8_copy(out->reason, sizeof(out->reason), first);
            }
        }
    }

    LOG_INFO("script: run %ls exit=%d dur=%lums timeout=%d",
             script_path, (int)exit_code, dur, timed_out ? 1 : 0);

    free(rout.buf);
    free(rerr.buf);
    CloseHandle(rd_out);
    CloseHandle(rd_err);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (job) CloseHandle(job);
    return true;
}

/* ============================================================
   请求/结果文件（逐行 key=value，UTF-8）
   ============================================================ */

static bool write_kv_file(const char* path, const char* const* lines, int nlines) {
    WCHAR wpath[MAX_PATH * 2] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH * 2) <= 0)
        return false;
    FILE* f = NULL;
    if (_wfopen_s(&f, wpath, L"wb") != 0 || !f) return false;
    for (int i = 0; i < nlines; i++) {
        fputs(lines[i], f);
        fputc('\n', f);
    }
    fclose(f);
    return true;
}

static char* read_whole_file_utf8(const char* path, long* outlen) {
    if (outlen) *outlen = 0;
    WCHAR wpath[MAX_PATH * 2] = L"";
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH * 2) <= 0)
        return NULL;
    FILE* f = NULL;
    if (_wfopen_s(&f, wpath, L"rb") != 0 || !f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0 || n > 1024 * 1024) { fclose(f); return NULL; }
    char* buf = (char*)calloc(1, (size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = '\0';
    if (outlen) *outlen = (long)got;
    return buf;
}

/* 在文本里按行找 key=，把值拷进 out（值包含 = 也安全，只切第一个） */
static void kv_get(const char* text, const char* key, char* out, int cap) {
    out[0] = '\0';
    if (!text || !key || cap <= 1) return;
    size_t klen = strlen(key);
    const char* p = text;
    while (*p) {
        const char* eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        /* 去行尾 \r */
        while (linelen > 0 && p[linelen - 1] == '\r') linelen--;
        if (linelen > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            size_t vlen = linelen - klen - 1;
            if (vlen >= (size_t)cap) vlen = (size_t)cap - 1;
            memcpy(out, p + klen + 1, vlen);
            out[vlen] = '\0';
            return;
        }
        if (!eol) break;
        p = eol + 1;
    }
}

bool lms_scrun_write_request(const char* req_path, const lms_scr_req_t* req) {
    char l_id[48], l_path[2048], l_sha[96], l_hmac[96], l_label[64],
         l_mode[48], l_timeout[48], l_args[512];
    _snprintf(l_id, sizeof(l_id), "id=%u", req->id);
    _snprintf(l_path, sizeof(l_path), "path=%s", req->path);
    _snprintf(l_sha, sizeof(l_sha), "sha256=%s", req->sha256);
    _snprintf(l_hmac, sizeof(l_hmac), "hmac=%s", req->hmac);
    _snprintf(l_label, sizeof(l_label), "label=%s", req->label);
    _snprintf(l_mode, sizeof(l_mode), "mode=%s", req->mode);
    _snprintf(l_timeout, sizeof(l_timeout), "timeout=%d", req->timeout_sec);
    _snprintf(l_args, sizeof(l_args), "args=%s", req->args);
    const char* lines[] = { l_id, l_path, l_sha, l_hmac, l_label, l_mode, l_timeout, l_args };
    return write_kv_file(req_path, lines, 8);
}

bool lms_scrun_read_request(const char* req_path, lms_scr_req_t* req) {
    memset(req, 0, sizeof(*req));
    char* text = read_whole_file_utf8(req_path, NULL);
    if (!text) return false;
    char v[2048];
    kv_get(text, "id", v, sizeof(v));          req->id = (unsigned)strtoul(v, NULL, 10);
    kv_get(text, "path", req->path, (int)sizeof(req->path));
    kv_get(text, "sha256", req->sha256, (int)sizeof(req->sha256));
    kv_get(text, "hmac", req->hmac, (int)sizeof(req->hmac));
    kv_get(text, "label", req->label, (int)sizeof(req->label));
    if (!req->label[0]) util_utf8_copy(req->label, sizeof(req->label), LMS_SCR_LABEL);
    kv_get(text, "mode", req->mode, (int)sizeof(req->mode));
    kv_get(text, "timeout", v, sizeof(v));     req->timeout_sec = atoi(v);
    kv_get(text, "args", req->args, (int)sizeof(req->args));
    free(text);
    return req->path[0] != '\0';
}

bool lms_scrun_result_path_for(const char* req_path, char* out, int cap) {
    if (!req_path || !out || cap < 16) return false;
    /* req-<id>.txt → res-<id>.txt；.run 结尾也行 */
    const char* name = strrchr(req_path, '\\');
    if (!name) name = strrchr(req_path, '/');
    name = name ? name + 1 : req_path;
    if (strncmp(name, "req-", 4) != 0) return false;
    size_t dirlen = (size_t)(name - req_path);
    _snprintf(out, cap, "%.*sres-%s", (int)dirlen, req_path, name + 4);
    return out[0] != '\0';
}

static bool write_result_file(const char* res_path, const lms_scr_run_t* r) {
    char l_state[48], l_ch[48], l_exit[48], l_dur[48], l_timeout[32],
         l_out[2200], l_err[2200], l_reason[192], l_sha[96];
    _snprintf(l_state, sizeof(l_state), "state=%s", r->state);
    _snprintf(l_ch, sizeof(l_ch), "ch=%s", r->ch);
    _snprintf(l_exit, sizeof(l_exit), "exit=%d", r->exit_code);
    _snprintf(l_dur, sizeof(l_dur), "dur=%lu", r->dur_ms);
    _snprintf(l_timeout, sizeof(l_timeout), "timed_out=%d", r->timed_out ? 1 : 0);
    _snprintf(l_out, sizeof(l_out), "out=%s", r->out);
    _snprintf(l_err, sizeof(l_err), "err=%s", r->err);
    _snprintf(l_reason, sizeof(l_reason), "reason=%s", r->reason);
    _snprintf(l_sha, sizeof(l_sha), "sha=%s", r->sha256);
    const char* lines[] = { l_state, l_ch, l_exit, l_dur, l_timeout, l_out, l_err, l_reason, l_sha };
    return write_kv_file(res_path, lines, 9);
}

bool lms_scrun_read_result(const char* res_path, lms_scr_run_t* out) {
    memset(out, 0, sizeof(*out));
    _snprintf(out->state, sizeof(out->state), "failed");
    out->exit_code = -1;
    char* text = read_whole_file_utf8(res_path, NULL);
    if (!text) return false;
    char v[256];
    kv_get(text, "state", out->state, (int)sizeof(out->state));
    kv_get(text, "ch", out->ch, (int)sizeof(out->ch));
    kv_get(text, "exit", v, sizeof(v));    out->exit_code = atoi(v);
    kv_get(text, "dur", v, sizeof(v));     out->dur_ms = (DWORD)strtoul(v, NULL, 10);
    kv_get(text, "timed_out", v, sizeof(v)); out->timed_out = (atoi(v) != 0);
    kv_get(text, "out", out->out, (int)sizeof(out->out));
    kv_get(text, "err", out->err, (int)sizeof(out->err));
    kv_get(text, "reason", out->reason, (int)sizeof(out->reason));
    kv_get(text, "sha", out->sha256, (int)sizeof(out->sha256));
    free(text);
    return out->state[0] != '\0';
}

/* ============================================================
   通道侧入口：验签后执行
   ============================================================ */

bool lms_scrun_exec_request(const char* req_path, const char* token,
                            const char* channel, lms_scr_run_t* out) {
    lms_scr_run_t local;
    if (!out) out = &local;
    memset(out, 0, sizeof(*out));
    _snprintf(out->state, sizeof(out->state), "rejected");
    out->exit_code = -1;
    util_utf8_copy(out->ch, sizeof(out->ch), channel ? channel : "");

    lms_scr_req_t req;
    if (!lms_scrun_read_request(req_path, &req)) {
        _snprintf(out->reason, sizeof(out->reason), "请求文件损坏");
        goto finish;
    }

    /* 本地路径规则（传送模式的文件在 ProgramData 下，同样满足盘符绝对） */
    {
        char err[128] = "";
        if (!lms_scr_local_path_ok(req.path, err, sizeof(err))) {
            _snprintf(out->reason, sizeof(out->reason), "路径不合法：%s", err);
            goto finish;
        }
    }

    WCHAR wpath[MAX_PATH * 2] = L"";
    MultiByteToWideChar(CP_UTF8, 0, req.path, -1, wpath, MAX_PATH * 2);

    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &fa)) {
        _snprintf(out->reason, sizeof(out->reason), "脚本文件不存在：%s", req.path);
        goto finish;
    }
    if (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        _snprintf(out->reason, sizeof(out->reason), "路径不是文件");
        goto finish;
    }
    {
        long long sz = ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        if (sz <= 0 || sz > LMS_SCRIPT_MAX_SIZE) {
            _snprintf(out->reason, sizeof(out->reason), "脚本大小超过上限");
            goto finish;
        }
    }

    /* sha256：先算实际值（审计回执要用），期望非空再比对 */
    if (!util_sha256_file(req.path, out->sha256, sizeof(out->sha256))) {
        _snprintf(out->reason, sizeof(out->reason), "读取脚本失败");
        goto finish;
    }
    if (req.sha256[0] && _stricmp(out->sha256, req.sha256) != 0) {
        _snprintf(out->reason, sizeof(out->reason), "脚本校验不符（可能已被更换）");
        goto finish;
    }

    /* HMAC：传送模式期望非空，必须有 token 才能验 —— 没有就拒绝执行。
       学习模式不带 hmac，靠上面的 sha256（若给了）兜底。 */
    if (req.hmac[0]) {
        if (!token || !token[0]) {
            _snprintf(out->reason, sizeof(out->reason), "本机未配置共享密钥，拒绝执行");
            goto finish;
        }
        unsigned char key[32];
        if (!lms_derive_key(token, req.label[0] ? req.label : LMS_SCR_LABEL, key)) {
            _snprintf(out->reason, sizeof(out->reason), "派生密钥失败");
            goto finish;
        }
        char expect[65] = "";
        if (!util_hmac_sha256_file(req.path, key, sizeof(key), expect, sizeof(expect)) ||
            _stricmp(expect, req.hmac) != 0) {
            _snprintf(out->reason, sizeof(out->reason), "脚本签名校验失败");
            goto finish;
        }
    }

    /* 全部通过：执行（sha256 已在 out 里，run_file 会清掉整个结构——先存下来） */
    {
        char sha[65] = "";
        util_utf8_copy(sha, sizeof(sha), out->sha256);
        lms_scrun_run_file(wpath, req.args, req.timeout_sec, out);
        util_utf8_copy(out->sha256, sizeof(out->sha256), sha);
        util_utf8_copy(out->ch, sizeof(out->ch), channel ? channel : "");
    }

finish:
    {
        char res[1024] = "";
        if (lms_scrun_result_path_for(req_path, res, sizeof(res))) {
            write_result_file(res, out);
        }
    }
    LOG_INFO("script: exec id=%u ch=%s state=%s exit=%d reason=%s",
             req.id, out->ch, out->state, out->exit_code, out->reason);
    return strcmp(out->state, "running") != 0 &&
           strcmp(out->state, "rejected") != 0;
}

/* ============================================================
   服务轮询线程
   ============================================================ */

static volatile long g_svc_stop = 0;
static HANDLE g_svc_thread = NULL;
static char g_svc_token[256] = "";

static void sync_script_dir(WCHAR* out, int cch) {
    out[0] = L'\0';
    WCHAR pd[MAX_PATH] = L"";
    if (GetEnvironmentVariableW(L"ProgramData", pd, MAX_PATH) == 0) {
        wcscpy(pd, L"C:\\ProgramData");
    }
    _snwprintf(out, (size_t)cch, L"%s\\LANTimeSync\\script", pd);
    out[cch - 1] = L'\0';
    CreateDirectoryW(pd, NULL);
    WCHAR sub[MAX_PATH * 2];
    _snwprintf(sub, MAX_PATH * 2, L"%s\\LANTimeSync", pd);
    CreateDirectoryW(sub, NULL);
    CreateDirectoryW(out, NULL);
}

static DWORD WINAPI scr_service_proc(LPVOID param) {
    (void)param;
    WCHAR dir[MAX_PATH * 2] = L"";
    sync_script_dir(dir, MAX_PATH * 2);

    while (!g_svc_stop) {
        WCHAR pattern[MAX_PATH * 2 + 16];
        _snwprintf(pattern, MAX_PATH * 2 + 16, L"%s\\req-*.txt", dir);
        pattern[MAX_PATH * 2 + 15] = L'\0';

        WIN32_FIND_DATAW fd;
        HANDLE hfind = FindFirstFileW(pattern, &fd);
        bool did_work = false;
        if (hfind != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                WCHAR full[MAX_PATH * 2 + 64];
                _snwprintf(full, MAX_PATH * 2 + 64, L"%s\\%s", dir, fd.cFileName);
                full[MAX_PATH * 2 + 63] = L'\0';

                /* 认领：改名 .run，抢不到说明已被领走 */
                WCHAR claimed[MAX_PATH * 2 + 64];
                wcscpy(claimed, full);
                size_t fl = wcslen(claimed);
                if (fl > 4 && _wcsicmp(claimed + fl - 4, L".txt") == 0) {
                    wcscpy(claimed + fl - 4, L".run");
                }
                DeleteFileW(claimed);
                if (!MoveFileW(full, claimed)) continue;

                char req_u8[MAX_PATH * 2] = "";
                WideCharToMultiByte(CP_UTF8, 0, claimed, -1, req_u8, sizeof(req_u8), NULL, NULL);

                char token_copy[256] = "";
                util_utf8_copy(token_copy, sizeof(token_copy), g_svc_token);

                lms_scr_run_t res;
                lms_scrun_exec_request(req_u8, token_copy, "service", &res);
                DeleteFileW(claimed);
                did_work = true;
                break;  /* 一次只处理一个，处理完重新扫描 */
            } while (FindNextFileW(hfind, &fd));
            FindClose(hfind);
        }

        if (!did_work) {
            for (int i = 0; i < 5 && !g_svc_stop; i++) Sleep(100);
        }
    }
    return 0;
}

bool lms_scrun_service_start(const char* token) {
    if (g_svc_thread) return true;
    util_utf8_copy(g_svc_token, sizeof(g_svc_token), token ? token : "");
    g_svc_stop = 0;
    g_svc_thread = CreateThread(NULL, 0, scr_service_proc, NULL, 0, NULL);
    if (!g_svc_thread) return false;
    LOG_INFO("script: service channel thread started");
    return true;
}

void lms_scrun_service_stop(void) {
    g_svc_stop = 1;
    if (g_svc_thread) {
        WaitForSingleObject(g_svc_thread, 3000);
        CloseHandle(g_svc_thread);
        g_svc_thread = NULL;
    }
}
