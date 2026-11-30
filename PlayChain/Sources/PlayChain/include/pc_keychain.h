#ifndef PC_KEYCHAIN_H
#define PC_KEYCHAIN_H

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

CF_ASSUME_NONNULL_BEGIN
CF_EXTERN_C_BEGIN

typedef struct {
    const char *db_path;                // .../PlayChain/<bundle>.v2.db, copied
    CFStringRef default_group;          // agrp for items added without one, retained
    CFArrayRef _Nullable groups;        // every group the app may name; NULL = no restriction
    void (*_Nullable log)(const char *msg);  // NULL = silent
} pc_config_t;

/// Sets the configuration and closes any open database; the next call reopens it. Thread-safe.
void pc_configure(const pc_config_t *cfg);

OSStatus pc_SecItemAdd(CFDictionaryRef attrs, CFTypeRef _Nullable * _Nullable result);
OSStatus pc_SecItemCopyMatching(CFDictionaryRef query, CFTypeRef _Nullable * _Nullable result);
OSStatus pc_SecItemUpdate(CFDictionaryRef query, CFDictionaryRef attrs);
OSStatus pc_SecItemDelete(CFDictionaryRef query);
SecKeyRef _Nullable pc_SecKeyCreateRandomKey(CFDictionaryRef params,
                                             CFErrorRef _Nullable * _Nullable error) CF_RETURNS_RETAINED;
OSStatus pc_SecKeyGeneratePair(CFDictionaryRef params, SecKeyRef _Nullable * _Nullable pub,
                               SecKeyRef _Nullable * _Nullable priv);

CF_EXTERN_C_END
CF_ASSUME_NONNULL_END

#endif
