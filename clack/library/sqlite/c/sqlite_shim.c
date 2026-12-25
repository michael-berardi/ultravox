extern void clack_free(void *);
/* The thin layer between Clack and the system's libsqlite3. Connections and statements are named by numbers that are never
 * used twice, so a closed one is an error and not a dangling pointer. Each call holds the lock of its connection: threads that
 * share one wait for each other, and one that closes it does not free it under another. */
#include <sqlite3.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *data; size_t len, cap; } Str;                  /* String of clack_rt.h */
typedef struct { uint8_t *data; size_t len, cap, elem_size; } Bytes;  /* Vec<u8> of clack_rt.h */

#define CACHED 64

typedef struct Stmt { struct Stmt *next; int64_t id; sqlite3_stmt *st; char *sql; int cached, busy, row; } Stmt;
typedef struct Db { struct Db *next; int64_t id; sqlite3 *db; Stmt *stmts; sqlite3_mutex *lock; int users, closed; } Db;

static Db *open_dbs;
static int64_t last_id;

static sqlite3_mutex *table_lock(void) { return sqlite3_mutex_alloc(SQLITE_MUTEX_STATIC_APP1); }

static void set_str(Str *out, const char *p, size_t len) {
    if (out->cap) clack_free(out->data);
    char *d = len ? malloc(len + 1) : NULL;
    if (!d) { out->data = ""; out->len = out->cap = 0; return; }
    memcpy(d, p, len);
    d[len] = 0;
    out->data = d;
    out->len = out->cap = len;
}

static int64_t fail(Str *msg, int code, const char *text) {
    set_str(msg, text, strlen(text));
    return code;
}

static int64_t db_fail(Str *msg, Db *d, int rc) {
    int code = sqlite3_extended_errcode(d->db);
    if ((code & 255) != (rc & 255)) return fail(msg, rc, sqlite3_errstr(rc));
    return fail(msg, code, sqlite3_errmsg(d->db));
}

static void leave_db(Db **at) {
    Db *d = *at;
    if (!d) return;
    sqlite3_mutex_leave(d->lock);
    sqlite3_mutex_enter(table_lock());
    int last = !--d->users && d->closed;
    sqlite3_mutex_leave(table_lock());
    if (last) { sqlite3_mutex_free(d->lock); free(d); }
}

/* The open connection with this number, locked until leave_db. */
static Db *enter_db(int64_t id) {
    sqlite3_mutex_enter(table_lock());
    Db *d = open_dbs;
    while (d && d->id != id) d = d->next;
    if (d) ++d->users;
    sqlite3_mutex_leave(table_lock());
    if (!d) return NULL;
    sqlite3_mutex_enter(d->lock);
    if (d->closed) leave_db(&d), d = NULL;  /* closed while this thread waited */
    return d;
}

static int64_t next_id(void) {
    sqlite3_mutex_enter(table_lock());
    int64_t id = ++last_id;
    sqlite3_mutex_leave(table_lock());
    return id;
}

#define USE(h) Db *d __attribute__((cleanup(leave_db))) = enter_db(h)
#define DB(h) USE(h); if (!d) return fail(msg, SQLITE_MISUSE, "the connection is closed")
#define ST(h, s) DB(h); Stmt *p = d->stmts; while (p && p->id != (s)) p = p->next; \
    if (!p) return fail(msg, SQLITE_MISUSE, "the statement is finalized")

int64_t clack_sq_open(Str path, int64_t flags, int64_t *out, Str *msg) {
    if (path.len != strlen(path.data)) return fail(msg, SQLITE_CANTOPEN, "the path has a NUL byte");
    Db *d = calloc(1, sizeof(*d));
    if (!d) return fail(msg, SQLITE_NOMEM, "out of memory");
    int rc = sqlite3_open_v2(path.data, &d->db, (int)flags, NULL);
    if (rc != SQLITE_OK) {
        int64_t got = d->db ? db_fail(msg, d, rc) : fail(msg, rc, sqlite3_errstr(rc));
        sqlite3_close(d->db);
        free(d);
        return got;
    }
    d->lock = sqlite3_mutex_alloc(SQLITE_MUTEX_FAST);
    if (!d->lock) { sqlite3_close(d->db); free(d); return fail(msg, SQLITE_NOMEM, "out of memory"); }
    sqlite3_extended_result_codes(d->db, 1);
    sqlite3_busy_timeout(d->db, 5000);
    d->id = next_id();
    sqlite3_mutex_enter(table_lock());
    d->next = open_dbs;
    open_dbs = d;
    sqlite3_mutex_leave(table_lock());
    *out = d->id;
    return 0;
}

static void drop_stmt(Db *d, Stmt *p) {
    Stmt **at = &d->stmts;
    while (*at != p) at = &(*at)->next;
    *at = p->next;
    sqlite3_finalize(p->st);
    free(p->sql);
    free(p);
}

int64_t clack_sq_close(int64_t h, Str *msg) {
    DB(h);
    while (d->stmts) drop_stmt(d, d->stmts);
    int rc = sqlite3_close(d->db);  /* rolls back an open transaction */
    if (rc != SQLITE_OK) return db_fail(msg, d, rc);
    sqlite3_mutex_enter(table_lock());
    Db **at = &open_dbs;
    while (*at != d) at = &(*at)->next;
    *at = d->next;
    d->closed = 1;  /* leave_db of the last user frees it */
    sqlite3_mutex_leave(table_lock());
    return 0;
}

int64_t clack_sq_busy_timeout(int64_t h, int64_t ms, Str *msg) {
    DB(h);
    sqlite3_busy_timeout(d->db, ms < 0 ? 0 : ms > INT32_MAX ? INT32_MAX : (int)ms);
    return 0;
}

int64_t clack_sq_changes(int64_t h) { USE(h); return d ? sqlite3_changes(d->db) : 0; }
int64_t clack_sq_last_rowid(int64_t h) { USE(h); return d ? sqlite3_last_insert_rowid(d->db) : 0; }
int64_t clack_sq_autocommit(int64_t h) { USE(h); return d ? sqlite3_get_autocommit(d->db) : 0; }

int64_t clack_sq_batch(int64_t h, Str sql, Str *msg) {
    DB(h);
    if (sql.len != strlen(sql.data)) return fail(msg, SQLITE_MISUSE, "the SQL has a NUL byte");
    const char *at = sql.data;
    while (*at) {
        sqlite3_stmt *st = NULL;
        int rc = sqlite3_prepare_v2(d->db, at, -1, &st, &at);
        if (rc != SQLITE_OK) return db_fail(msg, d, rc);
        if (!st) continue;
        while ((rc = sqlite3_step(st)) == SQLITE_ROW) {}
        int64_t got = rc == SQLITE_DONE ? 0 : db_fail(msg, d, rc);
        sqlite3_finalize(st);
        if (got) return got;
    }
    return 0;
}

int64_t clack_sq_prepare(int64_t h, Str sql, int64_t cached, int64_t *out, Str *msg) {
    DB(h);
    if (sql.len != strlen(sql.data)) return fail(msg, SQLITE_MISUSE, "the SQL has a NUL byte");
    if (cached) {
        for (Stmt *p = d->stmts; p; p = p->next) {
            if (p->cached && !p->busy && !strcmp(p->sql, sql.data)) {
                p->busy = 1;
                *out = p->id = next_id();
                return 0;
            }
        }
    }
    sqlite3_stmt *st = NULL, *more = NULL;
    const char *tail = NULL;
    int rc = sqlite3_prepare_v2(d->db, sql.data, -1, &st, &tail);
    if (rc != SQLITE_OK) return db_fail(msg, d, rc);
    if (!st) return fail(msg, SQLITE_MISUSE, "there is no statement in the SQL");
    if (sqlite3_prepare_v2(d->db, tail, -1, &more, NULL) != SQLITE_OK || more) {
        sqlite3_finalize(more);
        sqlite3_finalize(st);
        return fail(msg, SQLITE_MISUSE, "more than one statement; use execute_batch");
    }
    Stmt *p = calloc(1, sizeof(*p));
    char *copy = p ? malloc(sql.len + 1) : NULL;
    if (!copy) { free(p); sqlite3_finalize(st); return fail(msg, SQLITE_NOMEM, "out of memory"); }
    memcpy(copy, sql.data, sql.len + 1);
    p->id = next_id();
    p->st = st;
    p->sql = copy;
    p->cached = cached != 0;
    p->busy = 1;
    p->next = d->stmts;
    d->stmts = p;
    /* The newest are first: the oldest idle ones beyond the limit go. */
    int kept = 0;
    for (Stmt *q = d->stmts; q;) {
        Stmt *after = q->next;
        if (q->cached && ++kept > CACHED && !q->busy) drop_stmt(d, q);
        q = after;
    }
    *out = p->id;
    return 0;
}

/* Gives a statement back: a cached one is kept for the next time, under a new number, so that who gave it back cannot use it. */
int64_t clack_sq_release(int64_t h, int64_t s, Str *msg) {
    ST(h, s);
    if (!p->cached) { drop_stmt(d, p); return 0; }
    sqlite3_reset(p->st);
    sqlite3_clear_bindings(p->st);
    p->busy = p->row = 0;
    p->id = 0;
    return 0;
}

int64_t clack_sq_reset(int64_t h, int64_t s, int64_t count, Str *msg) {
    ST(h, s);
    sqlite3_reset(p->st);
    p->row = 0;
    if (count < 0) return 0;
    sqlite3_clear_bindings(p->st);
    if (count != sqlite3_bind_parameter_count(p->st)) return fail(msg, SQLITE_RANGE, "the number of values does not match the SQL");
    return 0;
}

#define BOUND(call) int rc = (call); return rc == SQLITE_OK ? 0 : db_fail(msg, d, rc)
int64_t clack_sq_bind_null(int64_t h, int64_t s, int64_t i, Str *msg) { ST(h, s); BOUND(sqlite3_bind_null(p->st, (int)i)); }
int64_t clack_sq_bind_int(int64_t h, int64_t s, int64_t i, int64_t v, Str *msg) { ST(h, s); BOUND(sqlite3_bind_int64(p->st, (int)i, v)); }
int64_t clack_sq_bind_float(int64_t h, int64_t s, int64_t i, double v, Str *msg) { ST(h, s); BOUND(sqlite3_bind_double(p->st, (int)i, v)); }
int64_t clack_sq_bind_text(int64_t h, int64_t s, int64_t i, Str v, Str *msg) {
    ST(h, s);
    BOUND(sqlite3_bind_text64(p->st, (int)i, v.data ? v.data : "", v.len, SQLITE_TRANSIENT, SQLITE_UTF8));
}
int64_t clack_sq_bind_blob(int64_t h, int64_t s, int64_t i, const Bytes *v, Str *msg) {
    ST(h, s);
    /* A null pointer would bind NULL, not an empty blob. */
    BOUND(v->len ? sqlite3_bind_blob64(p->st, (int)i, v->data, v->len, SQLITE_TRANSIENT) : sqlite3_bind_zeroblob(p->st, (int)i, 0));
}

/* The number of the parameter with this name, its ':', '@' or '$' included. */
int64_t clack_sq_parameter(int64_t h, int64_t s, Str name, int64_t *out, Str *msg) {
    ST(h, s);
    *out = name.len == strlen(name.data) ? sqlite3_bind_parameter_index(p->st, name.data) : 0;
    return *out ? 0 : fail(msg, SQLITE_RANGE, "there is no parameter with this name");
}

int64_t clack_sq_step(int64_t h, int64_t s, Str *msg) {
    ST(h, s);
    int rc = sqlite3_step(p->st);
    p->row = rc == SQLITE_ROW;
    if (rc == SQLITE_ROW || rc == SQLITE_DONE) return rc;
    int64_t got = db_fail(msg, d, rc);
    sqlite3_reset(p->st);
    return got;
}

int64_t clack_sq_column_count(int64_t h, int64_t s) {
    USE(h);
    Stmt *p = d ? d->stmts : NULL;
    while (p && p->id != s) p = p->next;
    if (!p) return 0;
    return sqlite3_column_count(p->st);
}

int64_t clack_sq_column_name(int64_t h, int64_t s, int64_t i, Str *out, Str *msg) {
    ST(h, s);
    const char *name = i >= 0 && i < sqlite3_column_count(p->st) ? sqlite3_column_name(p->st, (int)i) : NULL;
    if (!name) return fail(msg, SQLITE_RANGE, "there is no column at this index");
    set_str(out, name, strlen(name));
    return 0;
}

static int utf8(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        unsigned c = s[i];
        size_t more = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : 4;
        if (more == 4 || more >= n - i) return 0;
        for (size_t k = 1; k <= more; ++k) if ((s[i + k] & 0xc0) != 0x80) return 0;
        if ((c == 0xe0 && s[i + 1] < 0xa0) || (c == 0xed && s[i + 1] > 0x9f) || (c == 0xf0 && s[i + 1] < 0x90) || (c == 0xf4 && s[i + 1] > 0x8f)) return 0;
        i += more + 1;
    }
    return 1;
}

/* Returns the SQLite type of a column of the current row and fills the matching place. */
int64_t clack_sq_column(int64_t h, int64_t s, int64_t i, int64_t *n, double *f, Str *text, Bytes *blob, Str *msg) {
    USE(h);
    Stmt *p = d ? d->stmts : NULL;
    while (p && p->id != s) p = p->next;
    if (!p) return -fail(msg, SQLITE_MISUSE, "the statement is finalized");
    if (!p->row || i < 0 || i >= sqlite3_column_count(p->st)) return -fail(msg, SQLITE_RANGE, "there is no value at this index");
    int type = sqlite3_column_type(p->st, (int)i);
    if (type == SQLITE_INTEGER) *n = sqlite3_column_int64(p->st, (int)i);
    else if (type == SQLITE_FLOAT) *f = sqlite3_column_double(p->st, (int)i);
    else if (type == SQLITE_TEXT) {
        const unsigned char *v = sqlite3_column_text(p->st, (int)i);
        size_t len = (size_t)sqlite3_column_bytes(p->st, (int)i);
        if (!v) return -fail(msg, SQLITE_NOMEM, "out of memory");
        if (!utf8(v, len)) return -fail(msg, SQLITE_MISMATCH, "the text is not UTF-8");
        set_str(text, (const char *)v, len);
        if (text->len != len) return -fail(msg, SQLITE_NOMEM, "out of memory");
    } else if (type == SQLITE_BLOB) {
        const void *v = sqlite3_column_blob(p->st, (int)i);
        size_t len = (size_t)sqlite3_column_bytes(p->st, (int)i);
        if (len) {
            uint8_t *copy = v ? malloc(len) : NULL;
            if (!copy) return -fail(msg, SQLITE_NOMEM, "out of memory");
            memcpy(copy, v, len);
            clack_free(blob->data);
            blob->data = copy;
            blob->len = blob->cap = len;
        }
    }
    return type;
}
