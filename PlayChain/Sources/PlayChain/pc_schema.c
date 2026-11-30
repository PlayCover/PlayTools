#include <string.h>
#include "pc_internal.h"

#define P PC_PRIMARY
#define D PC_DEFAULT

#define PC_COMMON_ATTRS \
    {CFSTR("agrp"), PC_STR, P},           /* default: the app's default group, set in pc_item.c */ \
    {CFSTR("sync"), PC_NUM, P | D},       \
    {CFSTR("vwht"), PC_STR, P},           \
    {CFSTR("tkid"), PC_STR, P},           \
    {CFSTR("musr"), PC_DATA, P | D},      \
    {CFSTR("ggrp"), PC_STR, P},           \
    {CFSTR("tomb"), PC_NUM, D},           \
    {CFSTR("pdmn"), PC_STR, 0},           /* default "ak", set in pc_item.c */ \
    {CFSTR("cdat"), PC_DATE, 0},          \
    {CFSTR("mdat"), PC_DATE, 0}

static const pc_attr genp_attrs[] = {
    {CFSTR("acct"), PC_BLOB, P | D},
    {CFSTR("svce"), PC_BLOB, P | D},
    {CFSTR("scrp"), PC_NUM, 0},
    {CFSTR("invi"), PC_NUM, 0},
    {CFSTR("nega"), PC_NUM, 0},
    {CFSTR("cusi"), PC_NUM, 0},
    {CFSTR("crtr"), PC_NUM, 0},
    {CFSTR("type"), PC_NUM, 0},
    PC_COMMON_ATTRS,
};

static const pc_attr inet_attrs[] = {
    {CFSTR("acct"), PC_BLOB, P | D},
    {CFSTR("sdmn"), PC_BLOB, P | D},
    {CFSTR("srvr"), PC_BLOB, P | D},
    {CFSTR("ptcl"), PC_NUM, P | D},
    {CFSTR("atyp"), PC_BLOB, P | D},
    {CFSTR("port"), PC_NUM, P | D},
    {CFSTR("path"), PC_BLOB, P | D},
    {CFSTR("scrp"), PC_NUM, 0},
    {CFSTR("invi"), PC_NUM, 0},
    {CFSTR("nega"), PC_NUM, 0},
    {CFSTR("cusi"), PC_NUM, 0},
    {CFSTR("crtr"), PC_NUM, 0},
    {CFSTR("type"), PC_NUM, 0},
    PC_COMMON_ATTRS,
};

static const pc_attr cert_attrs[] = {
    {CFSTR("ctyp"), PC_NUM, P | D},
    {CFSTR("issr"), PC_DATA, P | D},
    {CFSTR("slnr"), PC_DATA, P | D},
    {CFSTR("cenc"), PC_NUM, 0},
    PC_COMMON_ATTRS,
};

// kcls and type are stored as numbers (recorded); apps pass strings ("1", "73"), which pc_coerce converts.
static const pc_attr keys_attrs[] = {
    {CFSTR("kcls"), PC_NUM, P | D},
    {CFSTR("klbl"), PC_DATA, P | D},
    {CFSTR("atag"), PC_BLOB, P | D},
    {CFSTR("crtr"), PC_NUM, P | D},
    {CFSTR("type"), PC_NUM, P | D},
    {CFSTR("bsiz"), PC_NUM, P | D},
    {CFSTR("esiz"), PC_NUM, P | D},
    {CFSTR("sdat"), PC_DATE, P | D},
    {CFSTR("edat"), PC_DATE, P | D},
    {CFSTR("perm"), PC_NUM, 0},
    {CFSTR("priv"), PC_NUM, 0},
    {CFSTR("modi"), PC_NUM, 0},
    {CFSTR("sens"), PC_NUM, 0},
    {CFSTR("asen"), PC_NUM, 0},
    {CFSTR("extr"), PC_NUM, 0},
    {CFSTR("next"), PC_NUM, 0},
    {CFSTR("encr"), PC_NUM, 0},
    {CFSTR("decr"), PC_NUM, 0},
    {CFSTR("drve"), PC_NUM, 0},
    {CFSTR("sign"), PC_NUM, 0},
    {CFSTR("vrfy"), PC_NUM, 0},
    {CFSTR("snrc"), PC_NUM, 0},
    {CFSTR("vyrc"), PC_NUM, 0},
    {CFSTR("wrap"), PC_NUM, 0},
    {CFSTR("unwp"), PC_NUM, 0},
    PC_COMMON_ATTRS,
};

#undef P
#undef D

#define PC_CLASS(tag, attrs) {tag, CFSTR(tag), attrs, sizeof(attrs) / sizeof(attrs[0])}
static const pc_class classes[] = {
    PC_CLASS("genp", genp_attrs),
    PC_CLASS("inet", inet_attrs),
    PC_CLASS("cert", cert_attrs),
    PC_CLASS("keys", keys_attrs),
};

const pc_class *pc_class_find(CFStringRef name) {
    if (CFGetTypeID(name) != CFStringGetTypeID()) return NULL;
    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
        if (CFEqual(classes[i].name, name)) return &classes[i];
    }
    return NULL;
}

const pc_class *pc_class_by_tag(const char *tag) {
    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
        if (strncmp(classes[i].tag, tag, 4) == 0) return &classes[i];
    }
    return NULL;
}

const pc_attr *pc_class_attr(const pc_class *cls, CFStringRef name) {
    for (size_t i = 0; i < cls->count; i++) {
        if (CFEqual(cls->attrs[i].name, name)) return &cls->attrs[i];
    }
    return NULL;
}

bool pc_class_is_password(const pc_class *cls) {
    return cls == &classes[0] || cls == &classes[1];
}

bool pc_string_int(CFStringRef text, int64_t *out) {
    int64_t n = CFStringGetIntValue(text);
    CFStringRef back = CFStringCreateWithFormat(NULL, NULL, CFSTR("%lld"), (long long)n);
    bool numeric = CFEqual(back, text);
    CFRelease(back);
    if (numeric) *out = n;
    return numeric;
}

CFTypeRef pc_coerce(const pc_class *cls, CFStringRef name, CFTypeRef value) {
    const pc_attr *attr = cls ? pc_class_attr(cls, name) : NULL;
    if (!attr) return CFRetain(value);
    CFTypeID type = CFGetTypeID(value);

    if (attr->kind == PC_NUM && type == CFBooleanGetTypeID()) {
        int64_t n = CFBooleanGetValue(value) ? 1 : 0;
        return CFNumberCreate(NULL, kCFNumberSInt64Type, &n);
    }
    if (attr->kind == PC_NUM && type == CFStringGetTypeID()) {
        int64_t n;
        if (pc_string_int(value, &n)) return CFNumberCreate(NULL, kCFNumberSInt64Type, &n);
    }
    if (attr->kind == PC_STR && type == CFNumberGetTypeID()) {
        int64_t n = 0;
        CFNumberGetValue(value, kCFNumberSInt64Type, &n);
        return CFStringCreateWithFormat(NULL, NULL, CFSTR("%lld"), (long long)n);
    }
    return CFRetain(value);
}
