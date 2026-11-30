#include <stdatomic.h>
#include <stdlib.h>
#include "pc_internal.h"

static void pc_set_int(CFMutableDictionaryRef dict, CFStringRef key, int64_t value) {
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt64Type, &value);
    CFDictionarySetValue(dict, key, number);
    CFRelease(number);
}

static void pc_log_once(atomic_bool *flag, const char *msg) {
    if (!atomic_exchange(flag, true)) pc_log("%s", msg);
}

static bool pc_is_secure_enclave(CFDictionaryRef dict) {
    CFTypeRef tkid = CFDictionaryGetValue(dict, kSecAttrTokenID);
    return tkid && CFEqual(tkid, kSecAttrTokenIDSecureEnclave);
}

/// The attributes a real keychain derives for a key (the Secure Enclave set when `se`).
static OSStatus pc_key_derive(SecKeyRef key, bool se, CFMutableDictionaryRef out) {
    CFDictionaryRef info = SecKeyCopyAttributes(key);
    if (!info) return errSecParam;
    CFTypeRef type = CFDictionaryGetValue(info, kSecAttrKeyType);
    CFTypeRef kcls = CFDictionaryGetValue(info, kSecAttrKeyClass);
    CFTypeRef bsiz = CFDictionaryGetValue(info, kSecAttrKeySizeInBits);
    CFTypeRef klbl = CFDictionaryGetValue(info, kSecAttrApplicationLabel);
    if (!type || !kcls || !bsiz || !klbl) {
        CFRelease(info);
        return errSecParam;
    }
    bool is_private = CFEqual(kcls, kSecAttrKeyClassPrivate);
    bool is_ec = CFEqual(type, kSecAttrKeyTypeECSECPrimeRandom);

    CFTypeRef type_n = pc_coerce(pc_class_find(kSecClassKey), kSecAttrKeyType, type);
    CFTypeRef kcls_n = pc_coerce(pc_class_find(kSecClassKey), kSecAttrKeyClass, kcls);
    CFDictionarySetValue(out, kSecAttrKeyType, type_n);
    CFDictionarySetValue(out, kSecAttrKeyClass, kcls_n);
    CFDictionarySetValue(out, kSecAttrKeySizeInBits, bsiz);
    CFDictionarySetValue(out, kSecAttrEffectiveKeySize, bsiz);
    CFDictionarySetValue(out, kSecAttrApplicationLabel, klbl);  // Security's own klbl, so it matches by construction
    CFRelease(type_n);
    CFRelease(kcls_n);
    CFRelease(info);

    pc_set_int(out, kSecAttrIsPermanent, 1);
    pc_set_int(out, CFSTR("priv"), 1);  // recorded: 1 for public keys too
    pc_set_int(out, kSecAttrCanDecrypt, is_private && !se);
    pc_set_int(out, kSecAttrCanDerive, is_private && is_ec);
    pc_set_int(out, kSecAttrCanEncrypt, !is_private);
    pc_set_int(out, kSecAttrCanSign, is_private);
    pc_set_int(out, kSecAttrCanVerify, !is_private);
    pc_set_int(out, kSecAttrCanWrap, !is_private);
    pc_set_int(out, CFSTR("modi"), !se);
    pc_set_int(out, kSecAttrIsExtractable, !se);
    pc_set_int(out, CFSTR("next"), se);
    if (!se) {
        pc_set_int(out, kSecAttrCanUnwrap, is_private);
        pc_set_int(out, kSecAttrIsSensitive, 0);
        pc_set_int(out, CFSTR("asen"), 0);
        pc_set_int(out, CFSTR("snrc"), 0);
        pc_set_int(out, CFSTR("vyrc"), 0);
    }
    return errSecSuccess;
}

static CFStringRef pc_string_of(CFTypeRef _Nullable value) {
    if (!value) return NULL;
    if (CFGetTypeID(value) == CFStringGetTypeID()) return CFRetain(value);
    int64_t n = 0;
    if (CFGetTypeID(value) != CFNumberGetTypeID() || !CFNumberGetValue(value, kCFNumberSInt64Type, &n)) return NULL;
    return CFStringCreateWithFormat(NULL, NULL, CFSTR("%lld"), (long long)n);
}

static CFDictionaryRef pc_rebuild_params(CFDictionaryRef attrs) {
    CFMutableDictionaryRef params = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                              &kCFTypeDictionaryValueCallBacks);
    CFStringRef type = pc_string_of(CFDictionaryGetValue(attrs, kSecAttrKeyType));
    CFStringRef kcls = pc_string_of(CFDictionaryGetValue(attrs, kSecAttrKeyClass));
    CFTypeRef bsiz = CFDictionaryGetValue(attrs, kSecAttrKeySizeInBits);
    if (type) CFDictionarySetValue(params, kSecAttrKeyType, type);
    // securityd defaults a missing kcls to public (0); SecKeyCreateWithData refuses to parse without one.
    CFDictionarySetValue(params, kSecAttrKeyClass, kcls ? kcls : kSecAttrKeyClassPublic);
    if (bsiz) CFDictionarySetValue(params, kSecAttrKeySizeInBits, bsiz);
    if (type) CFRelease(type);
    if (kcls) CFRelease(kcls);
    return params;
}

OSStatus pc_key_prepare_add(pc_query *q) {
    SecKeyRef key = NULL;
    if (q->value_ref) {
        if (CFGetTypeID(q->value_ref) != SecKeyGetTypeID()) return errSecParam;
        key = (SecKeyRef)CFRetain(q->value_ref);
    } else if (q->value_data) {
        CFDictionaryRef params = pc_rebuild_params(q->match);
        key = SecKeyCreateWithData(q->value_data, params, NULL);
        CFRelease(params);
        if (!key) {
            pc_log("key: SecItemAdd with unusable key data");
            return errSecParam;
        }
    } else {
        return errSecSuccess;
    }

    bool se = pc_is_secure_enclave(q->match);
    CFMutableDictionaryRef derived = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                               &kCFTypeDictionaryValueCallBacks);
    OSStatus status = pc_key_derive(key, se, derived);
    CFDataRef data = status == errSecSuccess ? SecKeyCopyExternalRepresentation(key, NULL) : NULL;
    CFRelease(key);
    if (status == errSecSuccess && !data) status = errSecParam;
    if (status != errSecSuccess) {
        CFRelease(derived);
        return status;
    }

    // The caller's attributes win (tag, label, capability overrides), except what identifies the key.
    CFStringRef identity[] = {kSecAttrKeyType, kSecAttrKeyClass, kSecAttrKeySizeInBits, kSecAttrEffectiveKeySize,
                              kSecAttrApplicationLabel};
    for (size_t i = 0; i < sizeof identity / sizeof identity[0]; i++) {
        CFDictionarySetValue(q->match, identity[i], CFDictionaryGetValue(derived, identity[i]));
        CFDictionaryRemoveValue(derived, identity[i]);
    }
    CFIndex count = CFDictionaryGetCount(derived);
    const void **keys = malloc(sizeof(void *) * (size_t)count * 2);
    const void **values = keys + count;
    CFDictionaryGetKeysAndValues(derived, keys, values);
    for (CFIndex i = 0; i < count; i++) {
        if (!CFDictionaryContainsKey(q->match, keys[i])) CFDictionarySetValue(q->match, keys[i], values[i]);
    }
    free(keys);
    CFRelease(derived);
    if (se && !CFDictionaryContainsKey(q->match, kSecAttrAccessible)) {
        CFDictionarySetValue(q->match, kSecAttrAccessible, CFSTR("dk"));
    }

    if (q->value_data) CFRelease(q->value_data);
    q->value_data = data;
    return errSecSuccess;
}

SecKeyRef pc_key_from_row(const pc_row *row) {
    if (!row->data) return NULL;
    CFDictionaryRef params = pc_rebuild_params(row->attrs);
    CFErrorRef error = NULL;
    SecKeyRef key = SecKeyCreateWithData(row->data, params, &error);
    if (!key) pc_log("key: rebuild failed (%ld)", error ? (long)CFErrorGetCode(error) : 0L);
    if (error) CFRelease(error);
    CFRelease(params);
    return key;
}

static atomic_bool logged_se;

static bool pc_wants_perm(CFDictionaryRef _Nullable dict) {
    CFTypeRef perm = dict ? CFDictionaryGetValue(dict, kSecAttrIsPermanent) : NULL;
    return perm && pc_truthy(perm);
}

/// What the real generator gets: type and size only, so it makes a plain software key and never touches
/// the real keychain, a token or access control.
static CFDictionaryRef pc_generation_params(CFDictionaryRef params, bool se) {
    CFMutableDictionaryRef gen = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                           &kCFTypeDictionaryValueCallBacks);
    if (se) {
        pc_log_once(&logged_se, "key: Secure Enclave requested; using a software P-256 key (it stays exportable)");
        int64_t bits = 256;
        CFNumberRef size = CFNumberCreate(NULL, kCFNumberSInt64Type, &bits);
        CFDictionarySetValue(gen, kSecAttrKeyType, kSecAttrKeyTypeECSECPrimeRandom);
        CFDictionarySetValue(gen, kSecAttrKeySizeInBits, size);
        CFRelease(size);
        return gen;
    }
    CFTypeRef type = CFDictionaryGetValue(params, kSecAttrKeyType);
    CFTypeRef bsiz = CFDictionaryGetValue(params, kSecAttrKeySizeInBits);
    if (type) CFDictionarySetValue(gen, kSecAttrKeyType, type);
    if (bsiz) CFDictionarySetValue(gen, kSecAttrKeySizeInBits, bsiz);
    return gen;
}

static OSStatus pc_key_store(SecKeyRef key, CFDictionaryRef params, CFDictionaryRef _Nullable half,
                             CFTypeRef _Nullable *_Nullable pref) {
    CFMutableDictionaryRef add = CFDictionaryCreateMutableCopy(NULL, 0, params);
    CFDictionaryRemoveValue(add, kSecPrivateKeyAttrs);
    CFDictionaryRemoveValue(add, kSecPublicKeyAttrs);
    if (half) {
        CFIndex count = CFDictionaryGetCount(half);
        const void **keys = malloc(sizeof(void *) * (size_t)count * 2);
        const void **values = keys + count;
        CFDictionaryGetKeysAndValues(half, keys, values);
        for (CFIndex i = 0; i < count; i++) CFDictionarySetValue(add, keys[i], values[i]);
        free(keys);
    }
    CFStringRef dropped[] = {kSecAttrIsPermanent, kSecAttrKeyType, kSecAttrKeySizeInBits};
    for (size_t i = 0; i < sizeof dropped / sizeof dropped[0]; i++) CFDictionaryRemoveValue(add, dropped[i]);
    CFDictionarySetValue(add, kSecClass, kSecClassKey);
    CFDictionarySetValue(add, kSecValueRef, key);
    if (pref) CFDictionarySetValue(add, kSecReturnPersistentRef, kCFBooleanTrue);
    OSStatus status = pc_SecItemAdd(add, pref);  // takes the lock itself; generation ran outside it
    CFRelease(add);
    return status;
}

static void pc_set_error(CFErrorRef *error, OSStatus status) {
    if (error) *error = CFErrorCreate(NULL, kCFErrorDomainOSStatus, status, NULL);
}

SecKeyRef pc_SecKeyCreateRandomKey(CFDictionaryRef params, CFErrorRef *error) {
    if (error) *error = NULL;
    bool se = pc_is_secure_enclave(params);
    CFDictionaryRef gen = pc_generation_params(params, se);
    SecKeyRef key = SecKeyCreateRandomKey(gen, error);
    CFRelease(gen);
    if (!key) return NULL;

    CFDictionaryRef priv = CFDictionaryGetValue(params, kSecPrivateKeyAttrs);
    if (pc_wants_perm(params) || pc_wants_perm(priv)) {
        // Recorded: only the private key is stored; the public half is derived from it on demand.
        OSStatus status = pc_key_store(key, params, priv, NULL);
        if (status != errSecSuccess) {
            CFRelease(key);
            pc_set_error(error, status);
            return NULL;
        }
    }
    return key;
}

OSStatus pc_SecKeyGeneratePair(CFDictionaryRef params, SecKeyRef *pub_out, SecKeyRef *priv_out) {
    if (pub_out) *pub_out = NULL;
    if (priv_out) *priv_out = NULL;
    bool se = pc_is_secure_enclave(params);
    CFDictionaryRef gen = pc_generation_params(params, se);
    CFErrorRef error = NULL;
    SecKeyRef priv = SecKeyCreateRandomKey(gen, &error);
    CFRelease(gen);
    if (!priv) {
        OSStatus status = error ? (OSStatus)CFErrorGetCode(error) : errSecParam;
        if (error) CFRelease(error);
        return status;
    }
    SecKeyRef pub = SecKeyCopyPublicKey(priv);

    CFDictionaryRef priv_attrs = CFDictionaryGetValue(params, kSecPrivateKeyAttrs);
    CFDictionaryRef pub_attrs = CFDictionaryGetValue(params, kSecPublicKeyAttrs);
    OSStatus status = errSecSuccess;
    CFTypeRef priv_pref = NULL;
    if (pc_wants_perm(params) || pc_wants_perm(priv_attrs)) {
        status = pc_key_store(priv, params, priv_attrs, &priv_pref);
    }
    if (status == errSecSuccess && pub && (pc_wants_perm(params) || pc_wants_perm(pub_attrs))) {
        status = pc_key_store(pub, params, pub_attrs, NULL);
    }
    if (priv_pref) {
        if (status != errSecSuccess) {
            const void *k = kSecValuePersistentRef, *v = priv_pref;
            CFDictionaryRef del = CFDictionaryCreate(NULL, &k, &v, 1, &kCFTypeDictionaryKeyCallBacks,
                                                     &kCFTypeDictionaryValueCallBacks);
            pc_SecItemDelete(del);
            CFRelease(del);
        }
        CFRelease(priv_pref);
    }
    if (status != errSecSuccess || !pub) {
        CFRelease(priv);
        if (pub) CFRelease(pub);
        return status != errSecSuccess ? status : errSecInternalComponent;
    }

    if (priv_out) *priv_out = priv;
    else CFRelease(priv);
    if (pub_out) *pub_out = pub;
    else CFRelease(pub);
    return errSecSuccess;
}
