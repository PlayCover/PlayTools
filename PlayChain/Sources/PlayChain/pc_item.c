#include <CommonCrypto/CommonDigest.h>
#include "pc_internal.h"

static bool pc_number(CFTypeRef value, int64_t *out) {
    CFTypeID type = CFGetTypeID(value);
    if (type == CFBooleanGetTypeID()) {
        *out = CFBooleanGetValue(value);
        return true;
    }
    if (type == CFNumberGetTypeID()) return CFNumberGetValue(value, kCFNumberSInt64Type, out), true;
    return false;
}

static bool pc_value_equal(CFTypeRef stored, CFTypeRef wanted) {
    int64_t a, b;
    bool a_num = pc_number(stored, &a), b_num = pc_number(wanted, &b);
    if (a_num && b_num) return a == b;
    if (a_num != b_num) {
        CFTypeRef text = a_num ? wanted : stored;
        int64_t n;
        return CFGetTypeID(text) == CFStringGetTypeID() && pc_string_int(text, &n) && n == (a_num ? a : b);
    }
    return CFEqual(stored, wanted);
}

typedef struct {
    const pc_row *row;
    bool ok;
} pc_match_ctx;

static void pc_match_entry(const void *key, const void *value, void *context) {
    pc_match_ctx *ctx = context;
    if (!ctx->ok) return;
    CFTypeRef stored = CFDictionaryGetValue(ctx->row->attrs, key);
    ctx->ok = stored && pc_value_equal(stored, value);
}

static bool pc_in_groups(CFTypeRef agrp) {
    CFArrayRef groups = pc_groups();
    if (!groups) return true;
    if (!agrp) return false;
    return CFEqual(agrp, pc_default_group()) ||
           CFArrayContainsValue(groups, CFRangeMake(0, CFArrayGetCount(groups)), agrp);
}

static bool pc_row_matches(const pc_query *q, const pc_row *row) {
    if (q->rowid && row->rowid != q->rowid) return false;

    // No kSecAttrSynchronizable means sync = 0 only (recorded), except a pure persistent-ref lookup.
    int sync = q->sync_given ? q->sync : (q->rowid ? -1 : 0);
    if (sync != -1) {
        CFTypeRef stored = CFDictionaryGetValue(row->attrs, kSecAttrSynchronizable);
        int64_t n = 0;
        if (stored) pc_number(stored, &n);
        if (n != sync) return false;
    }

    if (!CFDictionaryContainsKey(q->match, kSecAttrAccessGroup) &&
        !pc_in_groups(CFDictionaryGetValue(row->attrs, kSecAttrAccessGroup))) {
        return false;
    }

    pc_match_ctx ctx = {row, true};
    CFDictionaryApplyFunction(q->match, pc_match_entry, &ctx);
    return ctx.ok;
}

static OSStatus pc_find(pc_query *q, pc_rows *out) {
    *out = (pc_rows){0};
    const pc_class *cls = q->cls;
    if (q->rowid < 0) return errSecSuccess;
    if (!cls && q->rowid) cls = pc_store_class_of(q->rowid);
    if (!cls) return errSecSuccess;
    q->cls = cls;

    OSStatus status = pc_store_load(cls, q->rowid, out);
    if (status != errSecSuccess) return status;
    size_t kept = 0;
    for (size_t i = 0; i < out->count; i++) {
        if (pc_row_matches(q, &out->rows[i])) {
            out->rows[kept++] = out->rows[i];
        } else {
            CFRelease(out->rows[i].attrs);
            if (out->rows[i].data) CFRelease(out->rows[i].data);
        }
    }
    out->count = kept;
    return errSecSuccess;
}

void pc_item_stamp_sha1(CFMutableDictionaryRef attrs, CFDataRef data) {
    CFMutableDictionaryRef hashed = CFDictionaryCreateMutableCopy(NULL, 0, attrs);
    CFDictionaryRemoveValue(hashed, kSecAttrModificationDate);
    CFDictionaryRemoveValue(hashed, CFSTR("sha1"));
    CFDictionaryRemoveValue(hashed, CFSTR("UUID"));
    CFDataRef plist = CFPropertyListCreateData(NULL, hashed, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    CFRelease(hashed);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"  // SHA-1 is what securityd stores here
    CC_SHA1_CTX ctx;
    CC_SHA1_Init(&ctx);
    if (plist) CC_SHA1_Update(&ctx, CFDataGetBytePtr(plist), (CC_LONG)CFDataGetLength(plist));
    if (data) CC_SHA1_Update(&ctx, CFDataGetBytePtr(data), (CC_LONG)CFDataGetLength(data));
    uint8_t digest[CC_SHA1_DIGEST_LENGTH];
    CC_SHA1_Final(digest, &ctx);
#pragma clang diagnostic pop

    if (plist) CFRelease(plist);
    CFDataRef sha1 = CFDataCreate(NULL, digest, sizeof digest);
    CFDictionarySetValue(attrs, CFSTR("sha1"), sha1);
    CFRelease(sha1);
}

static CFTypeRef _Nullable pc_default_value(const pc_attr *attr) {
    static const int64_t zero = 0;
    switch (attr->kind) {
    case PC_BLOB: return CFRetain(CFSTR(""));
    case PC_STR: return CFRetain(CFSTR(""));
    case PC_DATA: return CFDataCreate(NULL, NULL, 0);
    case PC_NUM: return CFNumberCreate(NULL, kCFNumberSInt64Type, &zero);
    case PC_DATE: return CFDateCreate(NULL, 0);
    }
    return NULL;
}

static void pc_set_now(CFMutableDictionaryRef attrs, CFStringRef key) {
    CFDateRef now = CFDateCreate(NULL, CFAbsoluteTimeGetCurrent());
    CFDictionarySetValue(attrs, key, now);
    CFRelease(now);
}

static void pc_set_sync(CFMutableDictionaryRef attrs, int sync) {
    int64_t n = sync;
    CFNumberRef value = CFNumberCreate(NULL, kCFNumberSInt64Type, &n);
    CFDictionarySetValue(attrs, kSecAttrSynchronizable, value);
    CFRelease(value);
}

OSStatus pc_item_add(pc_query *q, CFTypeRef *result) {
    const pc_class *cls = q->cls;
    if (CFEqual(cls->name, kSecClassKey)) {
        OSStatus status = pc_key_prepare_add(q);
        if (status != errSecSuccess) return status;
    }
    CFMutableDictionaryRef attrs = CFDictionaryCreateMutableCopy(NULL, 0, q->match);
    pc_set_sync(attrs, q->sync);
    for (size_t i = 0; i < cls->count; i++) {
        const pc_attr *attr = &cls->attrs[i];
        if (!(attr->flags & PC_DEFAULT) || CFDictionaryContainsKey(attrs, attr->name)) continue;
        CFTypeRef value = pc_default_value(attr);
        if (value) CFDictionarySetValue(attrs, attr->name, value);
        if (value) CFRelease(value);
    }
    if (!CFDictionaryContainsKey(attrs, kSecAttrAccessGroup)) {
        CFDictionarySetValue(attrs, kSecAttrAccessGroup, pc_default_group());
    }
    if (!CFDictionaryContainsKey(attrs, kSecAttrAccessible)) {
        CFDictionarySetValue(attrs, kSecAttrAccessible, kSecAttrAccessibleWhenUnlocked);
    }
    pc_set_now(attrs, kSecAttrCreationDate);
    pc_set_now(attrs, kSecAttrModificationDate);
    CFUUIDRef uuid = CFUUIDCreate(NULL);
    CFStringRef uuid_string = CFUUIDCreateString(NULL, uuid);
    CFDictionarySetValue(attrs, CFSTR("UUID"), uuid_string);
    CFRelease(uuid_string);
    CFRelease(uuid);
    pc_item_stamp_sha1(attrs, q->value_data);

    OSStatus status = pc_store_begin();
    pc_row row = {0, attrs, q->value_data};
    if (status == errSecSuccess) status = pc_store_insert(cls, attrs, q->value_data, &row.rowid);
    if (status == errSecSuccess) status = pc_result_build(cls, &row, 1, q->ret, 1, true, result);
    if (status == errSecSuccess) {
        status = pc_store_commit();
    } else {
        pc_store_rollback();
    }
    if (status != errSecSuccess && result && *result) {  // commit failed after the result was built
        CFRelease(*result);
        *result = NULL;
    }
    CFRelease(attrs);
    return status;
}

OSStatus pc_item_copy(pc_query *q, CFTypeRef *result) {
    pc_rows rows;
    OSStatus status = pc_find(q, &rows);
    if (status != errSecSuccess) return status;
    if (rows.count == 0) {
        status = errSecItemNotFound;
    } else {
        size_t count = q->limit < 0 || (size_t)q->limit > rows.count ? rows.count : (size_t)q->limit;
        status = pc_result_build(q->cls, rows.rows, count, q->ret, q->limit, false, result);
    }
    pc_rows_free(&rows);
    return status;
}

typedef struct {
    const pc_class *cls;
    CFMutableDictionaryRef attrs;
} pc_apply_ctx;

static void pc_apply_change(const void *key, const void *value, void *context) {
    pc_apply_ctx *ctx = context;
    CFTypeRef coerced = pc_coerce(ctx->cls, key, value);
    CFDictionarySetValue(ctx->attrs, key, coerced);
    CFRelease(coerced);
}

OSStatus pc_item_update(pc_query *q, pc_query *changes) {
    OSStatus status = pc_store_begin();
    if (status != errSecSuccess) return status;
    pc_rows rows;
    status = pc_find(q, &rows);
    if (status == errSecSuccess && rows.count == 0) status = errSecItemNotFound;

    for (size_t i = 0; status == errSecSuccess && i < rows.count; i++) {
        pc_row *row = &rows.rows[i];
        pc_apply_ctx ctx = {q->cls, row->attrs};
        CFDictionaryApplyFunction(changes->match, pc_apply_change, &ctx);
        if (changes->sync_given) pc_set_sync(row->attrs, changes->sync);
        pc_set_now(row->attrs, kSecAttrModificationDate);
        CFDataRef data = changes->value_data ? changes->value_data : row->data;
        pc_item_stamp_sha1(row->attrs, data);
        status = pc_store_update(q->cls, row->rowid, row->attrs, data);
    }

    if (status == errSecSuccess) {
        status = pc_store_commit();
    } else {
        pc_store_rollback();
    }
    pc_rows_free(&rows);
    return status;
}

OSStatus pc_item_delete(pc_query *q) {
    OSStatus status = pc_store_begin();
    if (status != errSecSuccess) return status;
    pc_rows rows;
    status = pc_find(q, &rows);  // recorded: kSecMatchLimit is ignored
    if (status == errSecSuccess && rows.count == 0) status = errSecItemNotFound;
    for (size_t i = 0; status == errSecSuccess && i < rows.count; i++) status = pc_store_delete(rows.rows[i].rowid);

    if (status == errSecSuccess) {
        status = pc_store_commit();
    } else {
        pc_store_rollback();
    }
    pc_rows_free(&rows);
    return status;
}
