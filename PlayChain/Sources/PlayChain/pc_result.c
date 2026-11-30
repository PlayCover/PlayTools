#include <string.h>
#include "pc_internal.h"

// Persistent refs: 4-character class tag + big-endian rowid.

CFDataRef pc_persistent_ref(const pc_class *cls, int64_t rowid) {
    uint8_t bytes[12];
    memcpy(bytes, cls->tag, 4);
    for (int i = 0; i < 8; i++) bytes[4 + i] = (uint8_t)(rowid >> (56 - 8 * i));
    return CFDataCreate(NULL, bytes, sizeof bytes);
}

bool pc_persistent_ref_parse(CFTypeRef value, char *tag, int64_t *rowid) {
    if (CFGetTypeID(value) != CFDataGetTypeID() || CFDataGetLength(value) != 12) return false;
    const uint8_t *bytes = CFDataGetBytePtr(value);
    memcpy(tag, bytes, 4);
    tag[4] = 0;
    *rowid = 0;
    for (int i = 0; i < 8; i++) *rowid = (*rowid << 8) | bytes[4 + i];
    return pc_class_by_tag(tag) != NULL && *rowid > 0;
}

/// The DER form securityd stores for a plain protection class: SET { SEQUENCE { "prot", <pdmn> } }.
static CFDataRef pc_accc_der(CFStringRef pdmn) {
    char value[16] = {0};
    CFStringGetCString(pdmn, value, sizeof value, kCFStringEncodingUTF8);
    uint8_t len = (uint8_t)strlen(value);
    uint8_t bytes[32] = {0x31, len + 10, 0x30, len + 8, 0x0c, 4, 'p', 'r', 'o', 't', 0x0c, len};
    memcpy(bytes + 12, value, len);
    return CFDataCreate(NULL, bytes, 12 + len);
}

static CFMutableDictionaryRef pc_attr_dict(const pc_class *cls, const pc_row *row, unsigned ret, bool for_add) {
    CFMutableDictionaryRef dict = CFDictionaryCreateMutableCopy(NULL, 0, row->attrs);
    CFStringRef pdmn = CFDictionaryGetValue(row->attrs, kSecAttrAccessible);

    if (for_add) {
        CFDictionaryRemoveValue(dict, CFSTR("UUID"));
        CFDictionaryRemoveValue(dict, CFSTR("musr"));
        CFDictionaryRemoveValue(dict, CFSTR("tomb"));
        return dict;
    }

    // Mac quirks, from the recordings: asking for a ref adds `UUID` and `class`; exactly Ref + PersistentRef
    // adds `persistref`; exactly Data + PersistentRef reports `accc` as its raw DER instead of an object.
    if (ret & PC_RET_REF) {
        CFDictionarySetValue(dict, kSecClass, cls->name);
    } else {
        CFDictionaryRemoveValue(dict, CFSTR("UUID"));
    }
    if (ret == (PC_RET_REF | PC_RET_PREF)) {
        CFDataRef pref = pc_persistent_ref(cls, row->rowid);
        CFDictionarySetValue(dict, CFSTR("persistref"), pref);
        CFRelease(pref);
    }
    if (pdmn && CFGetTypeID(pdmn) == CFStringGetTypeID()) {
        CFTypeRef accc = ret == (PC_RET_DATA | PC_RET_PREF)
                             ? (CFTypeRef)pc_accc_der(pdmn)
                             : (CFTypeRef)SecAccessControlCreateWithFlags(NULL, pdmn, 0, NULL);
        if (accc) CFDictionarySetValue(dict, kSecAttrAccessControl, accc);
        if (accc) CFRelease(accc);
    }
    return dict;
}

static OSStatus pc_ref(const pc_class *cls, const pc_row *row, CFTypeRef *out) {
    if (pc_class_is_password(cls)) {
        // The Mac returns a legacy SecKeychainItem here, which can't exist without the file keychain.
        // Deliberate deviation: the persistent ref, which works anywhere a v_Ref is passed back in.
        *out = pc_persistent_ref(cls, row->rowid);
        return errSecSuccess;
    }
    if (CFEqual(cls->name, kSecClassKey)) {
        *out = pc_key_from_row(row);
    } else if (row->data) {
        *out = SecCertificateCreateWithData(NULL, row->data);
    } else {
        *out = NULL;
    }
    if (*out) return errSecSuccess;
    pc_log("result: cannot rebuild a ref for %s row %lld", cls->tag, row->rowid);
    return errSecDecode;
}

static OSStatus pc_item_value(const pc_class *cls, const pc_row *row, unsigned ret, bool for_add, CFTypeRef *out) {
    *out = NULL;
    switch (ret) {
    case PC_RET_DATA:
        *out = row->data ? CFRetain(row->data) : CFDataCreate(NULL, NULL, 0);
        return errSecSuccess;
    case PC_RET_ATTRS:
        *out = pc_attr_dict(cls, row, ret, for_add);
        return errSecSuccess;
    case PC_RET_REF:
        return pc_ref(cls, row, out);
    case PC_RET_PREF:
        *out = pc_persistent_ref(cls, row->rowid);
        return errSecSuccess;
    }

    // Two or more flags: one dictionary, always with the attributes (recorded).
    CFMutableDictionaryRef dict = pc_attr_dict(cls, row, ret, for_add);
    if (ret & PC_RET_DATA) {
        CFDataRef data = row->data ? CFRetain(row->data) : CFDataCreate(NULL, NULL, 0);
        CFDictionarySetValue(dict, kSecValueData, data);
        CFRelease(data);
    }
    if (ret & PC_RET_REF) {
        CFTypeRef ref = NULL;
        OSStatus status = pc_ref(cls, row, &ref);
        if (status != errSecSuccess) {
            CFRelease(dict);
            return status;
        }
        CFDictionarySetValue(dict, kSecValueRef, ref);
        CFRelease(ref);
    }
    if (ret & PC_RET_PREF) {
        CFDataRef pref = pc_persistent_ref(cls, row->rowid);
        CFDictionarySetValue(dict, kSecValuePersistentRef, pref);
        CFRelease(pref);
    }
    *out = dict;
    return errSecSuccess;
}

OSStatus pc_result_build(const pc_class *cls, pc_row *rows, size_t count, unsigned ret, CFIndex limit, bool for_add,
                         CFTypeRef *result) {
    if (!result) return errSecSuccess;
    *result = NULL;
    bool single = for_add || limit == 1;

    if (ret == 0) {
        // Recorded: no return flags gives no result for One, but an empty array for All.
        if (!single) *result = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
        return errSecSuccess;
    }
    if (single) return pc_item_value(cls, &rows[0], ret, for_add, result);

    CFMutableArrayRef array = CFArrayCreateMutable(NULL, (CFIndex)count, &kCFTypeArrayCallBacks);
    for (size_t i = 0; i < count; i++) {
        CFTypeRef value = NULL;
        OSStatus status = pc_item_value(cls, &rows[i], ret, false, &value);
        if (status != errSecSuccess) {
            CFRelease(array);
            return status;
        }
        CFArrayAppendValue(array, value);
        CFRelease(value);
    }
    *result = array;
    return errSecSuccess;
}
