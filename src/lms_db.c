/* 名单持久化（SQLite）。
 *
 * 为什么换 SQLite：名单是唯一会被反复整表覆盖、又要能被外部工具读的数据，
 * CSV 每次全量重写、没有事务，写到一半断电就整份没了；班里几十上百人时
 * 想按班级/IP 查一下也只能全量扫。库文件仍然是单文件、可拷走。
 *
 * 只把 SQLite 链进 teacher.exe：学生端不碰名单，没必要多背 700KB。 */

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "sqlite3.h"
#include "lms_db.h"
#include "lms_proto.h"
#include "util.h"

#define DB_DIRNAME  "LANTimeSync"
#define DB_FILENAME "roster.db"

static sqlite3* s_db;
static char     s_path[MAX_PATH];

const char* lms_db_file(void) { return s_path; }

static bool db_dir(char* out, int cap) {
    char prog[MAX_PATH] = "";
    if (!GetEnvironmentVariableA("ProgramData", prog, sizeof(prog))) return false;
    _snprintf(out, cap, "%s\\%s", prog, DB_DIRNAME);
    out[cap - 1] = '\0';
    return true;
}

static bool exec_sql(const char* sql, char* err, int errcap) {
    char* msg = NULL;
    if (sqlite3_exec(s_db, sql, NULL, NULL, &msg) != SQLITE_OK) {
        if (err) _snprintf(err, errcap, "%s", msg ? msg : "sqlite 执行失败");
        sqlite3_free(msg);
        return false;
    }
    return true;
}

bool lms_db_open(char* err, int errcap) {
    if (s_db) return true;
    if (err && errcap) err[0] = '\0';

    char dir[MAX_PATH + 32] = "";
    if (!db_dir(dir, sizeof(dir))) {
        if (err) _snprintf(err, errcap, "读不到 ProgramData 路径");
        return false;
    }

    /* 目录可能还没建（服务先起、或第一次导入早于启动流程） */
    if (GetFileAttributesA(dir) == INVALID_FILE_ATTRIBUTES) {
        CreateDirectoryA(dir, NULL);
        util_ensure_program_dir();
    }

    _snprintf(s_path, sizeof(s_path), "%s\\%s", dir, DB_FILENAME);
    s_path[sizeof(s_path) - 1] = '\0';

    if (sqlite3_open_v2(s_path, &s_db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
                        NULL) != SQLITE_OK) {
        if (err) _snprintf(err, errcap, "打开名单库失败：%s",
                           s_db ? sqlite3_errmsg(s_db) : "无法创建文件");
        if (s_db) { sqlite3_close(s_db); s_db = NULL; }
        return false;
    }

    /* 单进程读写，用默认回滚日志即可；busy_timeout 防止杀毒软件短暂占用时直接报错 */
    const char* schema =
        "PRAGMA busy_timeout=3000;"
        "PRAGMA synchronous=NORMAL;"
        "CREATE TABLE IF NOT EXISTS roster("
        "  id       INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  cls      TEXT NOT NULL DEFAULT '',"
        "  sid      TEXT NOT NULL DEFAULT '',"
        "  name     TEXT NOT NULL DEFAULT '',"
        "  ip       TEXT NOT NULL DEFAULT '',"
        "  seat     TEXT NOT NULL DEFAULT '',"
        "  added_at TEXT NOT NULL DEFAULT (datetime('now','localtime'))"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_roster_cls ON roster(cls);"
        "CREATE INDEX IF NOT EXISTS idx_roster_ip  ON roster(ip);"
        "PRAGMA user_version=1;";

    if (!exec_sql(schema, err, errcap)) {
        sqlite3_close(s_db);
        s_db = NULL;
        return false;
    }
    LOG_INFO("db: opened %s", s_path);
    return true;
}

void lms_db_close(void) {
    if (!s_db) return;
    sqlite3_close(s_db);
    s_db = NULL;
}

bool lms_db_roster_replace(const lms_roster_row_t* rows, int n, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!lms_db_open(err, errcap)) return false;
    if (!rows || n < 0) n = 0;

    if (!exec_sql("BEGIN IMMEDIATE", err, errcap)) return false;
    if (!exec_sql("DELETE FROM roster", err, errcap)) {
        exec_sql("ROLLBACK", NULL, 0);
        return false;
    }

    sqlite3_stmt* st = NULL;
    if (sqlite3_prepare_v2(s_db,
            "INSERT INTO roster(cls,sid,name,ip,seat) VALUES(?,?,?,?,?)",
            -1, &st, NULL) != SQLITE_OK) {
        if (err) _snprintf(err, errcap, "%s", sqlite3_errmsg(s_db));
        exec_sql("ROLLBACK", NULL, 0);
        return false;
    }

    bool ok = true;
    for (int i = 0; i < n && ok; i++) {
        sqlite3_bind_text(st, 1, rows[i].cls,  -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, rows[i].sid,  -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, rows[i].name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, rows[i].ip,   -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 5, rows[i].seat, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) != SQLITE_DONE) {
            if (err) _snprintf(err, errcap, "写入名单失败：%s", sqlite3_errmsg(s_db));
            ok = false;
        }
        sqlite3_reset(st);
    }
    sqlite3_finalize(st);

    if (!ok) {
        exec_sql("ROLLBACK", NULL, 0);
        return false;
    }
    if (!exec_sql("COMMIT", err, errcap)) {
        exec_sql("ROLLBACK", NULL, 0);
        return false;
    }
    return true;
}

int lms_db_roster_load(lms_roster_row_t* rows, int cap, char* err, int errcap) {
    if (err && errcap) err[0] = '\0';
    if (!rows || cap <= 0) return -1;
    if (!lms_db_open(err, errcap)) return -1;

    sqlite3_stmt* st = NULL;
    if (sqlite3_prepare_v2(s_db,
            "SELECT cls,sid,name,ip,seat FROM roster ORDER BY id LIMIT ?",
            -1, &st, NULL) != SQLITE_OK) {
        if (err) _snprintf(err, errcap, "%s", sqlite3_errmsg(s_db));
        return -1;
    }
    sqlite3_bind_int(st, 1, cap);

    int n = 0;
    while (sqlite3_step(st) == SQLITE_ROW && n < cap) {
        lms_roster_row_t* r = &rows[n];
        memset(r, 0, sizeof(*r));
        for (int c = 0; c < 5; c++) {
            const unsigned char* v = sqlite3_column_text(st, c);
            char* dst = (c == 0) ? r->cls : (c == 1) ? r->sid
                      : (c == 2) ? r->name : (c == 3) ? r->ip : r->seat;
            int dcap = (c == 0) ? (int)sizeof(r->cls) : (c == 1) ? (int)sizeof(r->sid)
                     : (c == 2) ? (int)sizeof(r->name) : (c == 3) ? (int)sizeof(r->ip)
                     : (int)sizeof(r->seat);
            _snprintf(dst, (size_t)dcap, "%s", v ? (const char*)v : "");
            dst[dcap - 1] = '\0';
        }
        n++;
    }
    sqlite3_finalize(st);
    return n;
}

int lms_db_roster_count(void) {
    if (!lms_db_open(NULL, 0)) return -1;

    sqlite3_stmt* st = NULL;
    if (sqlite3_prepare_v2(s_db, "SELECT COUNT(*) FROM roster", -1, &st, NULL) != SQLITE_OK)
        return -1;
    int n = 0;
    if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return n;
}

int lms_db_migrate_csv(char* err, int errcap) {
    if (err && errcap) err[0] = '\0';

    char csv[MAX_PATH] = "";
    lms_roster_default_path(csv, sizeof(csv));
    if (!csv[0] || GetFileAttributesA(csv) == INVALID_FILE_ATTRIBUTES) return 0;
    if (!lms_db_open(err, errcap)) return 0;

    lms_roster_row_t* rows =
        (lms_roster_row_t*)calloc(LMS_MAX_ROSTER, sizeof(*rows));
    if (!rows) return 0;

    char e[256] = "";
    int n = lms_roster_load(csv, rows, LMS_MAX_ROSTER, e, sizeof(e));
    if (n > 0) {
        if (lms_db_roster_replace(rows, n, e, sizeof(e))) {
            char bak[MAX_PATH + 16] = "";
            _snprintf(bak, sizeof(bak), "%s.migrated", csv);
            MoveFileExA(csv, bak, MOVEFILE_REPLACE_EXISTING);
            LOG_INFO("db: migrated %d row(s) from %s -> %s", n, csv, bak);
        } else {
            LOG_WARN("db: migrate failed: %s", e);
            n = 0;
        }
    }
    free(rows);
    return n;
}
