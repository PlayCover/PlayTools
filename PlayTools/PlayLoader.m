//
//  PlayLoader.m
//  PlayTools
//

#include <Foundation/Foundation.h>
#include <errno.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <pthread.h>

#import "PlayLoader.h"
#import <PlayTools/PlayTools-Swift.h>
#import <sys/utsname.h>
#import "NSObject+Swizzle.h"
#import <dlfcn.h>
#import <CommonCrypto/CommonDigest.h>
#import <mach-o/dyld.h>
#import <mach-o/loader.h>
#import <mach/mach.h>

@import PlayChain;

@import MachO;

// Get device model from playcover .plist
// With a null terminator
#define DEVICE_MODEL [[[PlaySettings shared] deviceModel] cStringUsingEncoding:NSUTF8StringEncoding]
#define OEM_ID [[[PlaySettings shared] oemID] cStringUsingEncoding:NSUTF8StringEncoding]
#define PLATFORM_IOS 2

// Define dyld_get_active_platform function for interpose
int dyld_get_active_platform(void);
int pt_dyld_get_active_platform(void) { return PLATFORM_IOS; }

// Change the machine output by uname to match expected output on iOS
static int pt_uname(struct utsname *uts) {
    uname(uts);
    strncpy(uts->machine, DEVICE_MODEL, sizeof(uts->machine) - 1);
    uts->machine[sizeof(uts->machine) - 1] = '\0';
    return 0;
}


// Update output of sysctl for key values hw.machine, hw.product and hw.target to match iOS output
// This spoofs the device type to apps allowing us to report as any iOS device
static int pt_sysctl(int *name, u_int types, void *buf, size_t *size, void *arg0, size_t arg1) {
    if (name[0] == CTL_HW && (name[1] == HW_MACHINE || name[0] == HW_PRODUCT)) {
        if (NULL == buf) {
            *size = strlen(DEVICE_MODEL) + 1;
        } else {
            if (*size > strlen(DEVICE_MODEL) + 1) {
                strcpy(buf, DEVICE_MODEL);
            } else {
                return ENOMEM;
            }
        }
        return 0;
    } else if (name[0] == CTL_HW && (name[1] == HW_TARGET)) {
        if (NULL == buf) {
            *size = strlen(OEM_ID) + 1;
        } else {
            if (*size > strlen(OEM_ID) + 1) {
                strcpy(buf, OEM_ID);
            } else {
                return ENOMEM;
            }
        }
        return 0;
    }

    return sysctl(name, types, buf, size, arg0, arg1);
}

static int pt_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen) {
    if ((strcmp(name, "hw.machine") == 0) || (strcmp(name, "hw.product") == 0) || (strcmp(name, "hw.model") == 0)) {
        if (oldp == NULL) {
            *oldlenp = strlen(DEVICE_MODEL) + 1;
            return 0;
        }
        else if (oldp != NULL) {
            if (*oldlenp < strlen(DEVICE_MODEL) + 1) {
                return ENOMEM;
            }
            strcpy((char *)oldp, DEVICE_MODEL);
            *oldlenp = strlen(DEVICE_MODEL) + 1;
            return 0;
        } else {
            int ret = sysctlbyname(name, oldp, oldlenp, newp, newlen);
            return ret;
        }
    } else if ((strcmp(name, "hw.target") == 0)) {
        if (oldp == NULL) {
            *oldlenp = strlen(OEM_ID) + 1;
            return 0;
        } else if (oldp != NULL) {
            if (*oldlenp < strlen(OEM_ID) + 1) {
                return ENOMEM;
            }
            strcpy((char *)oldp, OEM_ID);
            *oldlenp = strlen(OEM_ID) + 1;
            return 0;
        } else {
            int ret = sysctlbyname(name, oldp, oldlenp, newp, newlen);
            return ret;
        }
    } else {
        return sysctlbyname(name, oldp, oldlenp, newp, newlen);
    }
}

// Interpose the functions create the wrapper
DYLD_INTERPOSE(pt_dyld_get_active_platform, dyld_get_active_platform)
DYLD_INTERPOSE(pt_uname, uname)
DYLD_INTERPOSE(pt_sysctlbyname, sysctlbyname)
DYLD_INTERPOSE(pt_sysctl, sysctl)

// Interpose Apple Keychain functions. With PlayChain on, they go to the PlayChain core (PlayChain/),
// which is linked statically into this image, so its own Security calls reach the real API.

#define PC_DEBUG(...) do { if ([[PlaySettings shared] playChainDebugging]) NSLog(@"PC-DEBUG: " __VA_ARGS__); } while (0)

static void pt_playchain_log(const char *msg) {
    NSLog(@"PC-DEBUG: %s", msg);
}

// A stable, made-up team prefix for the default access group: apps that split `agrp` to find their
// team ID still get a well-formed one. The IPA's real prefix isn't available after re-signing.
static NSString *pt_playchain_default_group(NSString *bundleID) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    const char *utf8 = bundleID.UTF8String;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(utf8, (CC_LONG)strlen(utf8), digest);
    char prefix[11] = {0};
    for (int i = 0; i < 10; i++) prefix[i] = alphabet[digest[i] % 32];
    return [NSString stringWithFormat:@"%s.%@", prefix, bundleID];
}

// Configured on first use rather than at load, since keychain calls can arrive before PlayTools' setup.
static void pt_playchain_configure(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSString *bundleID = NSBundle.mainBundle.bundleIdentifier ?: @"Shared";
        // Fresh database next to the old <bundle>.db, which is left untouched.
        NSString *path = [NSString stringWithFormat:@"/Users/%@/Library/Containers/io.playcover.PlayCover/PlayChain/%@.v2.db",
                          NSUserName(), bundleID];
        NSString *group = pt_playchain_default_group(bundleID);
        pc_config_t config = {
            .db_path = path.fileSystemRepresentation,
            .default_group = (__bridge CFStringRef)group,
            .groups = NULL,
            .log = [[PlaySettings shared] playChainDebugging] ? pt_playchain_log : NULL,
        };
        pc_configure(&config);
    });
}

static OSStatus pt_SecItemCopyMatching(CFDictionaryRef query, CFTypeRef *result) {
    OSStatus status;
    if ([[PlaySettings shared] playChain]) {
        pt_playchain_configure();
        status = pc_SecItemCopyMatching(query, result);
    } else {
        status = SecItemCopyMatching(query, result);
    }
    PC_DEBUG(@"SecItemCopyMatching %@ → %d, %@", query, (int)status, result ? (__bridge id)*result : nil);
    return status;
}

static OSStatus pt_SecItemAdd(CFDictionaryRef attributes, CFTypeRef *result) {
    OSStatus status;
    if ([[PlaySettings shared] playChain]) {
        pt_playchain_configure();
        status = pc_SecItemAdd(attributes, result);
    } else {
        status = SecItemAdd(attributes, result);
    }
    PC_DEBUG(@"SecItemAdd %@ → %d, %@", attributes, (int)status, result ? (__bridge id)*result : nil);
    return status;
}

static OSStatus pt_SecItemUpdate(CFDictionaryRef query, CFDictionaryRef attributesToUpdate) {
    OSStatus status;
    if ([[PlaySettings shared] playChain]) {
        pt_playchain_configure();
        status = pc_SecItemUpdate(query, attributesToUpdate);
    } else {
        status = SecItemUpdate(query, attributesToUpdate);
    }
    PC_DEBUG(@"SecItemUpdate %@ with %@ → %d", query, attributesToUpdate, (int)status);
    return status;
}

static OSStatus pt_SecItemDelete(CFDictionaryRef query) {
    OSStatus status;
    if ([[PlaySettings shared] playChain]) {
        pt_playchain_configure();
        status = pc_SecItemDelete(query);
    } else {
        status = SecItemDelete(query);
    }
    PC_DEBUG(@"SecItemDelete %@ → %d", query, (int)status);
    return status;
}

static SecKeyRef pt_SecKeyCreateRandomKey(CFDictionaryRef parameters, CFErrorRef *error) {
    SecKeyRef key;
    if ([[PlaySettings shared] playChain]) {
        pt_playchain_configure();
        key = pc_SecKeyCreateRandomKey(parameters, error);
    } else {
        key = SecKeyCreateRandomKey(parameters, error);
    }
    PC_DEBUG(@"SecKeyCreateRandomKey %@ → %@", parameters, (__bridge id)key);
    return key;
}

// Deprecated, but some apps might still use it.
static OSStatus pt_SecKeyGeneratePair(CFDictionaryRef parameters, SecKeyRef *publicKey, SecKeyRef *privateKey) {
    OSStatus status;
    if ([[PlaySettings shared] playChain]) {
        pt_playchain_configure();
        status = pc_SecKeyGeneratePair(parameters, publicKey, privateKey);
    } else {
        status = SecKeyGeneratePair(parameters, publicKey, privateKey);
    }
    PC_DEBUG(@"SecKeyGeneratePair %@ → %d", parameters, (int)status);
    return status;
}

DYLD_INTERPOSE(pt_SecItemCopyMatching, SecItemCopyMatching)
DYLD_INTERPOSE(pt_SecItemAdd, SecItemAdd)
DYLD_INTERPOSE(pt_SecItemUpdate, SecItemUpdate)
DYLD_INTERPOSE(pt_SecItemDelete, SecItemDelete)
DYLD_INTERPOSE(pt_SecKeyCreateRandomKey, SecKeyCreateRandomKey)
DYLD_INTERPOSE(pt_SecKeyGeneratePair, SecKeyGeneratePair)

// iOS-only memory entitlements have no macOS meaning (no jetsam limit to raise), so claim them.
// SecTask isn't in the iOS SDK headers but Security exports it.
typedef struct CF_BRIDGED_TYPE(id) __SecTask *SecTaskRef;
CFTypeRef SecTaskCopyValueForEntitlement(SecTaskRef task, CFStringRef entitlement, CFErrorRef *error);
CFDictionaryRef SecTaskCopyValuesForEntitlements(SecTaskRef task, CFArrayRef entitlements, CFErrorRef *error);

static bool pt_isSpoofedEntitlement(CFStringRef key) {
    return key && (CFEqual(key, CFSTR("com.apple.developer.kernel.increased-memory-limit")) ||
                   CFEqual(key, CFSTR("com.apple.developer.kernel.extended-virtual-addressing")));
}

static CFTypeRef pt_SecTaskCopyValueForEntitlement(SecTaskRef task, CFStringRef entitlement, CFErrorRef *error) {
    if (pt_isSpoofedEntitlement(entitlement)) return kCFBooleanTrue; // CFBoolean constants ignore retain/release
    return SecTaskCopyValueForEntitlement(task, entitlement, error);
}

static CFDictionaryRef pt_SecTaskCopyValuesForEntitlements(SecTaskRef task, CFArrayRef entitlements, CFErrorRef *error) {
    CFDictionaryRef real = SecTaskCopyValuesForEntitlements(task, entitlements, error);
    if (!entitlements) return real;
    CFMutableDictionaryRef out = real ? CFDictionaryCreateMutableCopy(NULL, 0, real)
        : CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    bool hadReal = real != NULL;
    if (real) CFRelease(real);
    for (CFIndex i = 0; i < CFArrayGetCount(entitlements); i++) {
        CFStringRef key = CFArrayGetValueAtIndex(entitlements, i);
        if (pt_isSpoofedEntitlement(key)) CFDictionarySetValue(out, key, kCFBooleanTrue);
    }
    if (!hadReal && !CFDictionaryGetCount(out)) { CFRelease(out); return NULL; } // keep the real failure as-is
    if (error && *error) { CFRelease(*error); *error = NULL; }
    return out;
}

DYLD_INTERPOSE(pt_SecTaskCopyValueForEntitlement, SecTaskCopyValueForEntitlement)
DYLD_INTERPOSE(pt_SecTaskCopyValuesForEntitlements, SecTaskCopyValuesForEntitlements)

static uint8_t ue_status = 0;

static char const* ue_fix_filename(char const* filename) {
    static char UE_PATTERN[1024] = "//Users/";
    getlogin_r(UE_PATTERN + 8, sizeof(UE_PATTERN) - 8);
    
    char const* p = filename;
    if (ue_status == 2) {
        char const* last_p = p;
        while ((p = strstr(p, UE_PATTERN))) {
            last_p = ++p;
        }
        
        return last_p;
    }

    return p;
}

static int pt_open(char const* restrict filename, int oflag, ... ) {
    filename = ue_fix_filename(filename);

    if (oflag == O_CREAT) {
        int mod;
        va_list ap;
        va_start(ap, oflag);
        mod = va_arg(ap, int);
        va_end(ap);

        return open(filename, O_CREAT, mod);
    }

    return open(filename, oflag);
}

static int pt_stat(char const* restrict path, struct stat* restrict buf) {
    return stat(ue_fix_filename(path), buf);
}

static int pt_access(char const* path, int mode) {
    return access(ue_fix_filename(path), mode);
}

static int pt_rename(char const* restrict old_name, char const* restrict new_name) {
    return rename(ue_fix_filename(old_name), ue_fix_filename(new_name));
}

static int pt_unlink(char const* path) {
    return unlink(ue_fix_filename(path));
}

static NSMutableDictionary *thread_sleep_counters = nil;
static NSMutableDictionary *last_sleep_attempts = nil;
static dispatch_once_t thread_sleep_once;
static NSLock *thread_sleep_lock = nil;

static int pt_usleep(useconds_t time) {
    dispatch_once(&thread_sleep_once, ^{
        thread_sleep_counters = [NSMutableDictionary dictionary];
        last_sleep_attempts = [NSMutableDictionary dictionary];
        thread_sleep_lock = [[NSLock alloc] init];
        [thread_sleep_lock lock];
    });
    
    if ([[PlaySettings shared] blockSleepSpamming]) {
        int thread_id = pthread_mach_thread_np(pthread_self());
        NSNumber *threadKey = @(thread_id);

        BOOL exceeded_sleep_limit = NO;
        @synchronized (thread_sleep_counters) {
            int thread_sleep_counter = [thread_sleep_counters[threadKey] intValue];
            int last_sleep_attempt = [last_sleep_attempts[threadKey] intValue];

            if (time == 100000) {
                int timestamp = (int)[[NSDate date] timeIntervalSince1970];
                // If it sleeps too fast, increase counter
                if (timestamp - last_sleep_attempt < 2) {
                    thread_sleep_counter++;
                } else {
                    thread_sleep_counter = 1;
                }
                last_sleep_attempt = timestamp;
                thread_sleep_counters[threadKey] = @(thread_sleep_counter);
                last_sleep_attempts[threadKey] = @(last_sleep_attempt);
            }

            exceeded_sleep_limit = thread_sleep_counter > 100;
        }

        if (exceeded_sleep_limit) {
            // Stop this thread from spamming usleep calls
            NSLog(@"[PC] Thread %i exceeded usleep limit. Seem sus, stopping this "
                  @"thread FOREVER",
                  thread_id);
            
            [thread_sleep_lock lock];
            [thread_sleep_lock unlock];
            
            return 0;
        }
    }
    
    return usleep(time);
}


DYLD_INTERPOSE(pt_open, open)
DYLD_INTERPOSE(pt_stat, stat)
DYLD_INTERPOSE(pt_access, access)
DYLD_INTERPOSE(pt_rename, rename)
DYLD_INTERPOSE(pt_unlink, unlink)
DYLD_INTERPOSE(pt_usleep, usleep)

static void patchCryptid(void) {
    const struct mach_header_64 *mh = (const struct mach_header_64 *)_dyld_get_image_header(0);
    if (!mh || mh->magic != MH_MAGIC_64) return;
    const uint8_t *p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++, p += ((const struct load_command *)p)->cmdsize) {
        if (((const struct load_command *)p)->cmd != LC_ENCRYPTION_INFO_64) continue;
        struct encryption_info_command_64 *eic = (struct encryption_info_command_64 *)p;
        if (eic->cryptid) return;
        vm_address_t addr = (vm_address_t)&eic->cryptid;
        kern_return_t kr = vm_protect(mach_task_self(), addr, sizeof(eic->cryptid), false,
                                      VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
        if (kr != KERN_SUCCESS) {
            NSLog(@"[PlayTools] cryptid patch: vm_protect failed %#x", kr);
            return;
        }
        eic->cryptid = 1;
        vm_protect(mach_task_self(), addr, sizeof(eic->cryptid), false, VM_PROT_READ | VM_PROT_EXECUTE);
        return;
    }
}

@implementation PlayLoader

static void __attribute__((constructor)) initialize(void) {
    patchCryptid();
    [PlayCover launch];
    
    if (ue_status == 0) {
        if (PlayInfo.isUnrealEngine) {
            ue_status = 2;
        }
    }
    
    if (ue_status == 2) {
        PC_DEBUG(@"UnrealEngine Hooked");
    }

    if ([[PlaySettings shared] blockSleepSpamming]) {
        // Add an observer so we can unlock threads on app termination
        [[NSNotificationCenter defaultCenter] addObserverForName:UIApplicationWillTerminateNotification
                                                          object:nil
                                                           queue:[NSOperationQueue mainQueue]
                                                      usingBlock:^(NSNotification * _Nonnull note) {
            [thread_sleep_lock unlock];
        }];
    }
}

@end
