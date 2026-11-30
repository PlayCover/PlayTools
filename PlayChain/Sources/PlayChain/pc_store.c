#include <errno.h>
#include <libgen.h>
#include <sqlite3.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "pc_internal.h"

static sqlite3 *db;

static const char *const schema_sql =
    "PRAGMA journal_mode = WAL;"
    "CREATE TABLE IF NOT EXISTS item ("
    "  rowid INTEGER PRIMARY KEY,"
    "  class TEXT NOT NULL,"
    "  pk    BLOB NOT NULL,"
    "  attrs BLOB NOT NULL,"
    "  data  BLOB,"
    "  UNIQUE (class, pk));"
    "CREATE INDEX IF NOT EXISTS item_class ON item(class);"
    "PRAGMA user_version = 2;";

OSStatus pc_store_open(const char *path) {
    if (db) return errSecSuccess;
    char *dir = strdup(path);
    if (mkdir(dirname(dir), 0755) != 0 && errno != EEXIST) pc_log("store: cannot create %s", dir);
    free(dir);

    if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
        pc_log("store: cannot open %s: %s", path, db ? sqlite3_errmsg(db) : "out of memory");
        pc_store_close();
        return errSecNotAvailable;
    }
    sqlite3_busy_timeout(db, 2000);
    char *err = NULL;
    if (sqlite3_exec(db, schema_sql, NULL, NULL, &err) != SQLITE_OK) {
        pc_log("store: schema failed: %s", err ? err : "?");
        sqlite3_free(err);
        pc_store_close();
        return errSecNotAvailable;
    }
    return errSecSuccess;
}

void pc_store_close(void) {
    if (db) sqlite3_close(db);
    db = NULL;
}

static OSStatus pc_exec(const char *sql) {
    if (sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK) return errSecSuccess;
    pc_log("store: %s failed: %s", sql, sqlite3_errmsg(db));
    return errSecIO;
}

OSStatus pc_store_begin(void) { return pc_exec("BEGIN IMMEDIATE"); }
OSStatus pc_store_commit(void) { return pc_exec("COMMIT"); }
void pc_store_rollback(void) { pc_exec("ROLLBACK"); }

// pk: per primary attr, in schema order: kind tag, u32 length, canonical bytes.

static void pc_append(CFMutableDataRef out, uint8_t tag, const void *bytes, uint32_t len) {
    uint8_t be[4] = {len >> 24, len >> 16, len >> 8, len};
    CFDataAppendBytes(out, &tag, 1);
    CFDataAppendBytes(out, be, 4);
    if (len) CFDataAppendBytes(out, bytes, len);
}

static void pc_encode_value(CFMutableDataRef out, CFTypeRef value) {
    CFTypeID type = value ? CFGetTypeID(value) : 0;
    if (!value) {
        pc_append(out, 0, NULL, 0);
    } else if (type == CFStringGetTypeID()) {
        CFIndex max = CFStringGetMaximumSizeForEncoding(CFStringGetLength(value), kCFStringEncodingUTF8) + 1;
        char *buf = malloc(max);
        CFIndex used = 0;
        CFStringGetBytes(value, CFRangeMake(0, CFStringGetLength(value)), kCFStringEncodingUTF8, 0, false,
                         (UInt8 *)buf, max, &used);
        pc_append(out, 's', buf, (uint32_t)used);
        free(buf);
    } else if (type == CFDataGetTypeID()) {
        pc_append(out, 'd', CFDataGetBytePtr(value), (uint32_t)CFDataGetLength(value));
    } else if (type == CFNumberGetTypeID() || type == CFBooleanGetTypeID()) {
        int64_t n = 0;
        if (type == CFBooleanGetTypeID()) n = CFBooleanGetValue(value);
        else CFNumberGetValue(value, kCFNumberSInt64Type, &n);
        uint8_t be[8];
        for (int i = 0; i < 8; i++) be[i] = (uint8_t)(n >> (56 - 8 * i));
        pc_append(out, 'n', be, 8);
    } else if (type == CFDateGetTypeID()) {
        double t = CFDateGetAbsoluteTime(value);
        pc_append(out, 't', &t, sizeof t);
    } else {
        CFDataRef plist = CFPropertyListCreateData(NULL, value, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
        pc_append(out, 'p', plist ? CFDataGetBytePtr(plist) : NULL, plist ? (uint32_t)CFDataGetLength(plist) : 0);
        if (plist) CFRelease(plist);
    }
}

static CFDataRef pc_encode_pk(const pc_class *cls, CFDictionaryRef attrs) {
    CFMutableDataRef out = CFDataCreateMutable(NULL, 0);
    for (size_t i = 0; i < cls->count; i++) {
        if (cls->attrs[i].flags & PC_PRIMARY) pc_encode_value(out, CFDictionaryGetValue(attrs, cls->attrs[i].name));
    }
    return out;
}

static OSStatus pc_bind_blob(sqlite3_stmt *stmt, int index, CFDataRef _Nullable data) {
    int rc = data ? sqlite3_bind_blob(stmt, index, CFDataGetBytePtr(data), (int)CFDataGetLength(data),
                                      SQLITE_TRANSIENT)
                  : sqlite3_bind_null(stmt, index);
    return rc == SQLITE_OK ? errSecSuccess : errSecIO;
}

static OSStatus pc_write(const char *sql, const pc_class *cls, int64_t rowid, CFDictionaryRef attrs,
                         CFDataRef _Nullable data, int64_t *_Nullable out_rowid) {
    CFDataRef plist = CFPropertyListCreateData(NULL, attrs, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    if (!plist) {
        pc_log("store: attributes are not a property list");
        return errSecParam;
    }
    CFDataRef pk = pc_encode_pk(cls, attrs);
    sqlite3_stmt *stmt = NULL;
    OSStatus status = errSecIO;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK &&
        sqlite3_bind_text(stmt, 1, cls->tag, 4, SQLITE_STATIC) == SQLITE_OK &&
        pc_bind_blob(stmt, 2, pk) == errSecSuccess && pc_bind_blob(stmt, 3, plist) == errSecSuccess &&
        pc_bind_blob(stmt, 4, data) == errSecSuccess &&
        (rowid == 0 || sqlite3_bind_int64(stmt, 5, rowid) == SQLITE_OK)) {
        int rc = sqlite3_step(stmt);
        if (rc == SQLITE_DONE) {
            status = errSecSuccess;
            if (out_rowid) *out_rowid = sqlite3_last_insert_rowid(db);
        } else if ((rc & 0xff) == SQLITE_CONSTRAINT) {
            status = errSecDuplicateItem;
        }
    }
    if (status == errSecIO) pc_log("store: write failed: %s", sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    CFRelease(pk);
    CFRelease(plist);
    return status;
}

OSStatus pc_store_insert(const pc_class *cls, CFDictionaryRef attrs, CFDataRef data, int64_t *rowid) {
    return pc_write("INSERT INTO item (class, pk, attrs, data) VALUES (?1, ?2, ?3, ?4)", cls, 0, attrs, data,
                    rowid);
}

OSStatus pc_store_update(const pc_class *cls, int64_t rowid, CFDictionaryRef attrs, CFDataRef data) {
    return pc_write("UPDATE item SET class = ?1, pk = ?2, attrs = ?3, data = ?4 WHERE rowid = ?5", cls, rowid,
                    attrs, data, NULL);
}

OSStatus pc_store_delete(int64_t rowid) {
    sqlite3_stmt *stmt = NULL;
    OSStatus status = errSecIO;
    if (sqlite3_prepare_v2(db, "DELETE FROM item WHERE rowid = ?1", -1, &stmt, NULL) == SQLITE_OK &&
        sqlite3_bind_int64(stmt, 1, rowid) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_DONE) {
        status = errSecSuccess;
    }
    sqlite3_finalize(stmt);
    return status;
}

const pc_class *pc_store_class_of(int64_t rowid) {
    sqlite3_stmt *stmt = NULL;
    const pc_class *cls = NULL;
    if (sqlite3_prepare_v2(db, "SELECT class FROM item WHERE rowid = ?1", -1, &stmt, NULL) == SQLITE_OK &&
        sqlite3_bind_int64(stmt, 1, rowid) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char *tag = sqlite3_column_text(stmt, 0);
        if (tag) cls = pc_class_by_tag((const char *)tag);
    }
    sqlite3_finalize(stmt);
    return cls;
}

OSStatus pc_store_load(const pc_class *cls, int64_t rowid, pc_rows *out) {
    *out = (pc_rows){0};
    const char *sql = rowid > 0 ? "SELECT rowid, attrs, data FROM item WHERE class = ?1 AND rowid = ?2"
                                : "SELECT rowid, attrs, data FROM item WHERE class = ?1 ORDER BY rowid";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK ||
        sqlite3_bind_text(stmt, 1, cls->tag, 4, SQLITE_STATIC) != SQLITE_OK ||
        (rowid > 0 && sqlite3_bind_int64(stmt, 2, rowid) != SQLITE_OK)) {
        pc_log("store: load failed: %s", sqlite3_errmsg(db));
        sqlite3_finalize(stmt);
        return errSecIO;
    }

    size_t capacity = 0;
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        CFDataRef plist = CFDataCreate(NULL, sqlite3_column_blob(stmt, 1), sqlite3_column_bytes(stmt, 1));
        CFPropertyListRef attrs = CFPropertyListCreateWithData(NULL, plist, kCFPropertyListMutableContainers,
                                                               NULL, NULL);
        CFRelease(plist);
        if (!attrs || CFGetTypeID(attrs) != CFDictionaryGetTypeID()) {
            pc_log("store: row %lld has unreadable attributes, skipped", sqlite3_column_int64(stmt, 0));
            if (attrs) CFRelease(attrs);
            continue;
        }
        if (out->count == capacity) {
            capacity = capacity ? capacity * 2 : 8;
            out->rows = reallocf(out->rows, capacity * sizeof(pc_row));
            if (!out->rows) abort();
        }
        CFDataRef data = sqlite3_column_type(stmt, 2) == SQLITE_NULL
                             ? NULL
                             : CFDataCreate(NULL, sqlite3_column_blob(stmt, 2), sqlite3_column_bytes(stmt, 2));
        out->rows[out->count++] = (pc_row){sqlite3_column_int64(stmt, 0), (CFMutableDictionaryRef)attrs, data};
    }
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        pc_log("store: load failed: %s", sqlite3_errmsg(db));
        pc_rows_free(out);
        return errSecIO;
    }
    return errSecSuccess;
}

void pc_rows_free(pc_rows *rows) {
    for (size_t i = 0; i < rows->count; i++) {
        CFRelease(rows->rows[i].attrs);
        if (rows->rows[i].data) CFRelease(rows->rows[i].data);
    }
    free(rows->rows);
    *rows = (pc_rows){0};
}
