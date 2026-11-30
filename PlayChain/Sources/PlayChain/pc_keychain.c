#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_internal.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    char *db_path;
    CFStringRef default_group;
    CFArrayRef groups;
    void (*_Atomic log)(const char *msg);  // atomic: pc_log runs outside the lock
} config;

void pc_configure(const pc_config_t *cfg) {
    pthread_mutex_lock(&lock);
    pc_store_close();
    free(config.db_path);
    if (config.default_group) CFRelease(config.default_group);
    if (config.groups) CFRelease(config.groups);
    config.db_path = strdup(cfg->db_path);
    config.default_group = CFRetain(cfg->default_group);
    config.groups = cfg->groups ? CFRetain(cfg->groups) : NULL;
    config.log = cfg->log;
    pthread_mutex_unlock(&lock);
}

// Callers hold the lock (pc_enter), so pc_configure can't free these underneath them.
CFStringRef pc_default_group(void) { return config.default_group; }
CFArrayRef pc_groups(void) { return config.groups; }

void pc_log(const char *fmt, ...) {
    void (*log)(const char *msg) = config.log;
    if (!log) return;
    char msg[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof msg, fmt, args);
    va_end(args);
    log(msg);
}

/// Takes the lock and opens the store; on success the caller must unlock.
static OSStatus pc_enter(void) {
    pthread_mutex_lock(&lock);
    OSStatus status = config.db_path ? pc_store_open(config.db_path) : errSecNotAvailable;
    if (status != errSecSuccess) {
        if (!config.db_path) fprintf(stderr, "PlayChain: used before pc_configure\n");
        pthread_mutex_unlock(&lock);
    }
    return status;
}

static void pc_leave(void) { pthread_mutex_unlock(&lock); }

OSStatus pc_SecItemAdd(CFDictionaryRef attrs, CFTypeRef *result) {
    if (result) *result = NULL;
    pc_query q;
    OSStatus status = pc_query_parse(attrs, PC_USE_ADD, &q);
    if (status == errSecSuccess && (status = pc_enter()) == errSecSuccess) {
        status = pc_item_add(&q, result);
        pc_leave();
    }
    pc_log("SecItemAdd → %d", (int)status);
    pc_query_free(&q);
    return status;
}

OSStatus pc_SecItemCopyMatching(CFDictionaryRef query, CFTypeRef *result) {
    if (result) *result = NULL;
    pc_query q;
    OSStatus status = pc_query_parse(query, PC_USE_SEARCH, &q);
    if (status == errSecSuccess && (status = pc_enter()) == errSecSuccess) {
        status = pc_item_copy(&q, result);
        pc_leave();
    }
    pc_log("SecItemCopyMatching → %d", (int)status);
    pc_query_free(&q);
    return status;
}

OSStatus pc_SecItemUpdate(CFDictionaryRef query, CFDictionaryRef attrs) {
    pc_query q, changes;
    OSStatus status = pc_query_parse(query, PC_USE_SEARCH, &q);
    OSStatus changes_status = pc_query_parse(attrs, PC_USE_CHANGES, &changes);
    if (status == errSecSuccess) status = changes_status;
    if (status == errSecSuccess && (status = pc_enter()) == errSecSuccess) {
        status = pc_item_update(&q, &changes);
        pc_leave();
    }
    pc_log("SecItemUpdate → %d", (int)status);
    pc_query_free(&q);
    pc_query_free(&changes);
    return status;
}

OSStatus pc_SecItemDelete(CFDictionaryRef query) {
    pc_query q;
    OSStatus status = pc_query_parse(query, PC_USE_SEARCH, &q);
    if (status == errSecSuccess && (status = pc_enter()) == errSecSuccess) {
        status = pc_item_delete(&q);
        pc_leave();
    }
    pc_log("SecItemDelete → %d", (int)status);
    pc_query_free(&q);
    return status;
}
