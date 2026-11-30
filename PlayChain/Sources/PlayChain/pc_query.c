#include <stdatomic.h>
#include "pc_internal.h"

static atomic_bool logged_accc;

typedef struct {
    pc_query *q;
    pc_use use;
    OSStatus status;
} pc_parse_ctx;

bool pc_truthy(CFTypeRef value) {
    if (CFGetTypeID(value) == CFBooleanGetTypeID()) return CFBooleanGetValue(value);
    if (CFGetTypeID(value) == CFNumberGetTypeID()) {
        int64_t n = 0;
        CFNumberGetValue(value, kCFNumberSInt64Type, &n);
        return n != 0;
    }
    return false;
}

static bool pc_has_prefix(CFStringRef key, CFStringRef prefix) {
    return CFStringHasPrefix(key, prefix);
}

static void pc_parse_entry(const void *k, const void *v, void *context) {
    pc_parse_ctx *ctx = context;
    pc_query *q = ctx->q;
    CFStringRef key = k;
    CFTypeRef value = v;
    if (ctx->status != errSecSuccess) return;
    if (CFGetTypeID(key) != CFStringGetTypeID()) {
        ctx->status = errSecParam;
        return;
    }

    bool is_return = pc_has_prefix(key, CFSTR("r_"));
    if (ctx->use == PC_USE_CHANGES &&
        (CFEqual(key, kSecClass) || is_return || pc_has_prefix(key, CFSTR("m_")))) {
        ctx->status = errSecNoSuchAttr;
        return;
    }

    if (CFEqual(key, kSecClass)) {
        return;
    } else if (CFEqual(key, kSecReturnData)) {
        if (pc_truthy(value)) q->ret |= PC_RET_DATA;
    } else if (CFEqual(key, kSecReturnAttributes)) {
        if (pc_truthy(value)) q->ret |= PC_RET_ATTRS;
    } else if (CFEqual(key, kSecReturnRef)) {
        if (pc_truthy(value)) q->ret |= PC_RET_REF;
    } else if (CFEqual(key, kSecReturnPersistentRef)) {
        if (pc_truthy(value)) q->ret |= PC_RET_PREF;
    } else if (is_return) {
        return;
    } else if (CFEqual(key, kSecMatchLimit)) {
        if (CFEqual(value, kSecMatchLimitAll)) {
            q->limit = -1;
        } else if (CFEqual(value, kSecMatchLimitOne)) {
            q->limit = 1;
        } else if (CFGetTypeID(value) == CFNumberGetTypeID()) {
            CFNumberGetValue(value, kCFNumberCFIndexType, &q->limit);
            if (q->limit <= 0) ctx->status = errSecParam;
        } else {
            ctx->status = errSecParam;
        }
    } else if (pc_has_prefix(key, CFSTR("m_")) || pc_has_prefix(key, CFSTR("u_")) ||
               CFEqual(key, kSecUseDataProtectionKeychain)) {
        return;  // other match/use keys (case-insensitive, auth UI, …) are accepted and ignored; recorded
    } else if (CFEqual(key, kSecValueData)) {
        if (CFGetTypeID(value) != CFDataGetTypeID()) {
            ctx->status = errSecParam;
            return;
        }
        q->value_data = CFRetain(value);
    } else if (CFEqual(key, kSecValueRef)) {
        q->value_ref = CFRetain(value);
    } else if (CFEqual(key, kSecValuePersistentRef)) {
        char tag[5];
        if (!pc_persistent_ref_parse(value, tag, &q->rowid)) {
            ctx->status = errSecParam;
            return;
        }
        const pc_class *cls = pc_class_by_tag(tag);
        if (q->cls && cls != q->cls) q->rowid = -1;
        if (!q->cls) q->cls = cls;
    } else if (pc_has_prefix(key, CFSTR("v_"))) {
        return;
    } else if (CFEqual(key, kSecAttrAccessControl)) {
        // Not a plist value, so it can't be stored; results rebuild accc from pdmn.
        if (!atomic_exchange(&logged_accc, true)) pc_log("kSecAttrAccessControl is accepted and dropped (no biometric gating)");
        return;
    } else if (CFEqual(key, kSecAttrSynchronizable)) {
        if (CFEqual(value, kSecAttrSynchronizableAny)) {
            if (ctx->use != PC_USE_SEARCH) {
                ctx->status = errSecParam;
                return;
            }
            q->sync = -1;
        } else {
            q->sync = pc_truthy(value) ? 1 : 0;
        }
        q->sync_given = true;
    } else {
        CFTypeRef coerced = pc_coerce(q->cls, key, value);
        CFDictionarySetValue(q->match, key, coerced);
        CFRelease(coerced);
    }
}

OSStatus pc_query_parse(CFDictionaryRef dict, pc_use use, pc_query *q) {
    *q = (pc_query){
        .match = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks),
        .limit = 1,
    };
    if (!dict || CFGetTypeID(dict) != CFDictionaryGetTypeID()) return errSecParam;

    CFTypeRef cls_name = CFDictionaryGetValue(dict, kSecClass);
    if (cls_name && use != PC_USE_CHANGES) {
        q->cls = pc_class_find(cls_name);
        if (!q->cls) return errSecNoSuchClass;
    }

    pc_parse_ctx ctx = {q, use, errSecSuccess};
    CFDictionaryApplyFunction(dict, pc_parse_entry, &ctx);
    if (ctx.status != errSecSuccess) return ctx.status;

    // Recorded: a persistent ref alone is enough to copy or delete.
    if (use != PC_USE_CHANGES && !q->cls && !(use == PC_USE_SEARCH && q->rowid)) return errSecParam;
    return errSecSuccess;
}

void pc_query_free(pc_query *q) {
    if (q->match) CFRelease(q->match);
    if (q->value_data) CFRelease(q->value_data);
    if (q->value_ref) CFRelease(q->value_ref);
    *q = (pc_query){0};
}
