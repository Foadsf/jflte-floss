// SPDX-License-Identifier: Apache-2.0
/*
 * The small libraries Samsung's radio, GPS and camera code asks for settings and services:
 *   libfloatingfeature            model features, from /vendor/etc/floating_feature.xml
 *   libsecnativefeature           operator features, from Samsung's /product, /prism or /odm "omc" folders
 *   libsemnativecarrierfeature    the same per SIM card, from /omr or /optics (plus JsonCpp, see build.sh)
 *   libengmode_client             asks Samsung's EngineeringModeService for a debug token
 *   libvkmanager_vendor           asks Samsung's vaultkeeper service for a tamper-proof store
 * LineageOS has none of the omc folders and neither service. There the stock libraries answer every question with the
 * caller's default or an error; these do the same without looking. One source, one -D per library.
 */
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define API __attribute__((visibility("default")))
#define KEEP __attribute__((used))   // an inline method nothing here calls would be dropped

#ifdef FLOATING
struct Feature { const char *name, *value; };
static struct { Feature *list; size_t count; } features;

// The file is a flat list of <NAME>value</NAME> lines inside one element; the first entry of a name counts.
static const char *find(const char *name) {
    for (size_t i = 0; i < features.count; i++) if (!strcmp(features.list[i].name, name)) return features.list[i].value;
    return nullptr;
}
static void load() {
    FILE *f = fopen("/vendor/etc/floating_feature.xml", "re");
    if (!f) return;
    char *text = nullptr; size_t size = 0, got = 0;
    do {
        char *more = static_cast<char *>(realloc(text, size + 16384 + 1));
        if (!more) break;
        text = more; got = fread(text + size, 1, 16384, f); size += got;
    } while (got);
    fclose(f);
    if (!text) return;
    text[size] = 0;
    for (char *p = text; (p = strchr(p, '<'));) {
        char *name = ++p, *end = strchr(p, '>');
        if (!end) break;
        p = end + 1;
        if (*name == '/' || *name == '?' || *name == '!') continue;
        char *value = p, *next = strchr(p, '<');
        size_t n = static_cast<size_t>(end - name);
        if (!next || next == value || next[1] != '/' || strncmp(next + 2, name, n) || next[2 + n] != '>') continue;
        Feature *more = static_cast<Feature *>(realloc(features.list, (features.count + 1) * sizeof(Feature)));
        if (!more) break;
        *end = *next = 0; p = next + 1; features.list = more;
        if (!find(name)) features.list[features.count++] = {name, value};
    }
    // text stays: the list points into it
}
class API SemFloatingFeature {
  public:
    static SemFloatingFeature *getInstance();
    KEEP bool getEnableStatus(const char *name) { return getEnableStatus(name, false); }
    bool getEnableStatus(const char *name, bool other);
    KEEP int getInteger(const char *name) { return getInteger(name, -1); }
    int getInteger(const char *name, int other);
    KEEP const char *getString(const char *name) { return getString(name, const_cast<char *>("")); }
    const char *getString(const char *name, char *other);
};
SemFloatingFeature *SemFloatingFeature::getInstance() {
    static pthread_once_t once = PTHREAD_ONCE_INIT; static SemFloatingFeature me;
    pthread_once(&once, load); return &me;
}
bool SemFloatingFeature::getEnableStatus(const char *name, bool other) {
    const char *v = find(name);
    if (v && (!strcmp(v, "TRUE") || !strcmp(v, "true"))) return true;
    return other;
}
int SemFloatingFeature::getInteger(const char *name, int other) { const char *v = find(name); return v ? atoi(v) : other; }
const char *SemFloatingFeature::getString(const char *name, char *other) { const char *v = find(name); return v ? v : other; }
#define CLASS SemFloatingFeature
#define C_NAME(x) FloatingFeature_##x
#endif

#ifdef NATIVE
class API SecNativeFeature {
  public:
    static SecNativeFeature *getInstance();
    KEEP bool getEnableStatus(const char *) { return false; }
    KEEP bool getEnableStatus(const char *, bool other) { return other; }
    KEEP bool getEnableStatus(int, const char *) { return false; }
    KEEP bool getEnableStatus(int, const char *, bool other) { return other; }
    KEEP int getInteger(const char *) { return -1; }
    KEEP int getInteger(const char *, int other) { return other; }
    KEEP int getInteger(int, const char *) { return -1; }
    KEEP int getInteger(int, const char *, int other) { return other; }
    KEEP const char *getString(const char *) { return ""; }
    KEEP const char *getString(const char *, char *other) { return other; }
    KEEP const char *getString(int, const char *) { return ""; }
    KEEP const char *getString(int, const char *, char *other) { return other; }
};
SecNativeFeature *SecNativeFeature::getInstance() { static SecNativeFeature me; return &me; }
#define CLASS SecNativeFeature
#define C_NAME(x) SecNativeFeature_##x
#endif

#ifdef CLASS    // the C functions both feature libraries offer
extern "C" {
API int C_NAME(getEnableStatus)(const char *n) { return CLASS::getInstance()->getEnableStatus(n); }
API int C_NAME(getEnableStatusWithDefault)(const char *n, int other) { return CLASS::getInstance()->getEnableStatus(n, other != 0); }
API int C_NAME(getInteger)(const char *n) { return CLASS::getInstance()->getInteger(n); }
API int C_NAME(getIntegerWithDefault)(const char *n, int other) { return CLASS::getInstance()->getInteger(n, other); }
API const char *C_NAME(getString)(const char *n) { return CLASS::getInstance()->getString(n); }
API const char *C_NAME(getStringWithDefault)(const char *n, char *other) { return CLASS::getInstance()->getString(n, other); }
}
#endif

#ifdef CARRIER
class API SemNativeCarrierFeature {
  public:
    static SemNativeCarrierFeature *getInstance();
    KEEP bool getEnableStatus(int, const char *, bool other, bool) { return other; }
    KEEP int getInt(int, const char *, int other, bool) { return other; }
    KEEP long getLong(int, const char *, long other, bool) { return other; }
    KEEP double getDouble(int, const char *, double other, bool) { return other; }
    KEEP const char *getString(int, const char *, const char *other, bool) { return other; }
};
SemNativeCarrierFeature *SemNativeCarrierFeature::getInstance() { static SemNativeCarrierFeature me; return &me; }
#endif

#ifdef ENGMODE
// Stock waits up to timeout_ms for the service before it gives this answer.
extern "C" API uint32_t getStatus(int /*mode*/, int /*timeout_ms*/) { return ENGMODE_NO_SERVICE; }
#endif

#ifdef VAULT
class API VaultKeeperManager {
  public:
    static VaultKeeperManager *getInstance();
    int checkDataWritable();
    int destroy();
};
VaultKeeperManager *VaultKeeperManager::getInstance() { return nullptr; }
int VaultKeeperManager::checkDataWritable() { return -40; }
int VaultKeeperManager::destroy() { return -40; }
#endif
