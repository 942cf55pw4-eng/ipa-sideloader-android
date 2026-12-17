#include <jni.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>
#include <android/log.h>
#define PLOG(...) __android_log_print(ANDROID_LOG_INFO, "PairNative", __VA_ARGS__)

extern "C" {
char *sideload_init();
char *sideload_anisette(const char *url);
char *sideload_login_start(const char *email, const char *password, const char *url);
char *sideload_two_factor(const char *code);
char *sideload_connect();
char *sideload_pair();
char *sideload_sign(const char *ipa, const char *cert, const char *prov, const char *key);
char *sideload_install(const char *ipa);
void sideload_abort();
void sideload_free(char *ptr);

char *auth_login(const char *email, const char *password, const char *anisette_json);
char *auth_verify_2fa(const char *code);
char *auth_send_device_2fa();
void auth_string_free(char *ptr);

char *usb_bridge_connect(int fd, int iface, int ep_in, int ep_out,
                         int packet_size, int vid, int pid);
char *usb_bridge_connect_path(const char *path, int iface, int ep_in, int ep_out,
                              int packet_size, int vid, int pid);
void usb_bridge_string_free(char *ptr);
void usb_bridge_close();
int mux_bridge_start(const char *socket_path);
const char *mux_bridge_handshake();
}

static jstring to_jstring(JNIEnv *env, char *raw) {
    if (raw == nullptr) return env->NewStringUTF("");
    jstring result = env->NewStringUTF(raw);
    sideload_free(raw);
    return result;
}
static jstring auth_to_jstring(JNIEnv *env, char *raw) {
    if (raw == nullptr) return env->NewStringUTF("");
    jstring result = env->NewStringUTF(raw);
    auth_string_free(raw);
    return result;
}
static std::string from_jstring(JNIEnv *env, jstring value) {
    if (value == nullptr) return std::string();
    const char *chars = env->GetStringUTFChars(value, nullptr);
    std::string result(chars != nullptr ? chars : "");
    if (chars != nullptr) env->ReleaseStringUTFChars(value, chars);
    return result;
}

struct FfiError { int32_t code; int32_t sub_code; const char* message; };

static std::string ffi_err_msg(void* err) {
    if (!err) return "";
    auto* e = (FfiError*)err;
    if (e->message) return std::string(e->message);
    return "ffi error code=" + std::to_string(e->code);
}

static std::string do_pair_via_idevice(const std::string& socketPath, const std::string& pairPath) {
    void* lib = dlopen("libidevice_ffi.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return std::string("{\"ok\":false,\"feature\":\"pair\",\"detail\":\"dlopen libidevice_ffi.so failed: ") + dlerror() + "\"}";

    auto err_free = (void(*)(void*))dlsym(lib, "idevice_error_free");
    auto addr_new = (void*(*)(const char*, void**))dlsym(lib, "idevice_usbmuxd_unix_addr_new");
    auto addr_free = (void(*)(void*))dlsym(lib, "idevice_usbmuxd_addr_free");
    auto provider_new = (void*(*)(void*, uint32_t, const char*, uint32_t, const char*, void**))dlsym(lib, "usbmuxd_provider_new");
    auto provider_free = (void(*)(void*))dlsym(lib, "idevice_provider_free");
    auto lockdown_connect = (void*(*)(void*, void**))dlsym(lib, "lockdownd_connect");
    auto lockdown_free = (void(*)(void*))dlsym(lib, "lockdownd_client_free");
    // (client, host_id, system_buid, host_name, &pairing_file) -> err
    auto lockdown_pair = (void*(*)(void*, const char*, const char*, const char*, void**))dlsym(lib, "lockdownd_pair");
    auto pf_serialize = (void*(*)(void*, uint8_t**, size_t*))dlsym(lib, "idevice_pairing_file_serialize");
    auto pf_free = (void(*)(void*))dlsym(lib, "idevice_pairing_file_free");

    char missing[256] = {0};
    if(!addr_new) strcat(missing," addr_new");
    if(!provider_new) strcat(missing," provider_new");
    if(!lockdown_connect) strcat(missing," lockdown_connect");
    if(!lockdown_pair) strcat(missing," lockdown_pair");
    if(missing[0]) return std::string("{\"ok\":false,\"feature\":\"pair\",\"detail\":\"missing symbols:") + missing + "\"}";

    PLOG("addr_new %s", socketPath.c_str());
    void* addr = nullptr;
    void* err = addr_new(socketPath.c_str(), &addr);
    if(err) { std::string m=ffi_err_msg(err); PLOG("addr_new err %s", m.c_str()); if(err_free) err_free(err); return std::string("{\"ok\":false,\"feature\":\"pair\",\"detail\":\"addr_new: ") + m + "\"}"; }
    PLOG("addr_new ok %p", addr);

    PLOG("provider_new...");
    void* provider = nullptr;
    err = provider_new(addr, 0, "000000000001", 1, "ipa-sideloader", &provider);
    if(err) { if(addr_free) addr_free(addr); std::string m=ffi_err_msg(err); PLOG("provider_new err %s", m.c_str()); if(err_free) err_free(err); return std::string("{\"ok\":false,\"feature\":\"pair\",\"detail\":\"provider_new: ") + m + "\"}"; }
    PLOG("provider_new ok %p", provider);

    PLOG("lockdownd_connect...");
    void* lockdown = nullptr;
    err = lockdown_connect(provider, &lockdown);
    if(provider_free) provider_free(provider);
    if(err) { std::string m=ffi_err_msg(err); PLOG("lockdownd_connect err %s", m.c_str()); if(err_free) err_free(err); return std::string("{\"ok\":false,\"feature\":\"pair\",\"detail\":\"lockdownd_connect: ") + m + "\"}"; }
    PLOG("lockdownd_connect ok %p", lockdown);

    PLOG("lockdownd_pair...");
    void* pairing_file = nullptr;
    const char* host_id = "00000000-0000-0000-0000-000000000001";
    const char* system_buid = "00000000-0000-0000-0000-000000000002";
    const char* host_name = "IPA-Sideloader";
    err = lockdown_pair(lockdown, host_id, system_buid, host_name, &pairing_file);
    if(lockdown_free) lockdown_free(lockdown);
    if(err) { std::string m=ffi_err_msg(err); PLOG("lockdownd_pair err %s", m.c_str()); if(err_free) err_free(err); return std::string("{\"ok\":false,\"feature\":\"pair\",\"detail\":\"lockdownd_pair: ") + m + "\"}"; }
    PLOG("lockdownd_pair ok %p", pairing_file);

    std::string saved = "not_saved";
    if(pf_serialize && pairing_file) {
        uint8_t* data = nullptr; size_t size = 0;
        void* serr = pf_serialize(pairing_file, &data, &size);
        if(!serr && data && size>0) {
            FILE* f = fopen(pairPath.c_str(), "wb");
            if(f){ fwrite(data,1,size,f); fclose(f); saved = pairPath; }
            else saved = "fopen_failed";
        } else {
            saved = serr ? ("serialize_err:" + ffi_err_msg(serr)) : "serialize_empty";
            if(serr && err_free) err_free(serr);
        }
        if(data) free(data);
    }
    if(pf_free && pairing_file) pf_free(pairing_file);
    PLOG("pair done saved=%s", saved.c_str());
    return std::string("{\"ok\":true,\"feature\":\"pair\",\"detail\":\"lockdownd_pair ok\",\"pairing_file\":\"") + saved + "\"}";
}

extern "C" {

JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativeInit(JNIEnv *env, jclass) {
    return to_jstring(env, sideload_init());
}
JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativeAnisette(JNIEnv *env, jclass, jstring url) {
    std::string u = from_jstring(env, url);
    return to_jstring(env, sideload_anisette(u.c_str()));
}
JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativeLoginStart(
        JNIEnv *env, jclass, jstring email, jstring password, jstring anisetteJson) {
    std::string e = from_jstring(env, email);
    std::string p = from_jstring(env, password);
    std::string a = from_jstring(env, anisetteJson);
    return auth_to_jstring(env, auth_login(e.c_str(), p.c_str(), a.c_str()));
}
JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativeTwoFactor(JNIEnv *env, jclass, jstring code) {
    std::string c = from_jstring(env, code);
    return auth_to_jstring(env, auth_verify_2fa(c.c_str()));
}
JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativeConnect(
        JNIEnv *env, jclass, jint fd, jint iface, jint ep_in, jint ep_out,
        jint packet_size, jint vid, jint pid) {
    char *raw = usb_bridge_connect(fd, iface, ep_in, ep_out, packet_size, vid, pid);
    if (raw == nullptr) return env->NewStringUTF("{\"ok\":false,\"error\":\"native alloc failed\"}");
    jstring result = env->NewStringUTF(raw);
    usb_bridge_string_free(raw);
    return result;
}
JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativeConnectPath(
        JNIEnv *env, jclass, jstring path, jint iface, jint ep_in, jint ep_out,
        jint packet_size, jint vid, jint pid) {
    std::string p = from_jstring(env, path);
    char *raw = usb_bridge_connect_path(p.c_str(), iface, ep_in, ep_out, packet_size, vid, pid);
    if (raw == nullptr) return env->NewStringUTF("{\"ok\":false,\"error\":\"native alloc failed\"}");
    jstring result = env->NewStringUTF(raw);
    usb_bridge_string_free(raw);
    return result;
}
JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativePair(JNIEnv *env, jclass, jstring socketPath) {
    std::string path = from_jstring(env, socketPath);
    if (path.empty()) path = "/data/local/tmp/usbmuxd_sideload.sock";

    // In-app mux bridge mode: remove stale socket, start our own bridge.
    unlink(path.c_str());
    int rc = mux_bridge_start(path.c_str());
    const char *hs = mux_bridge_handshake();
    bool hs_ok = (hs && std::strstr(hs, "ok ") == hs);
    PLOG("handshake ok=%d hs=%s", hs_ok?1:0, hs?hs:"null");
    if (rc != 0 || !hs_ok) {
        char buf[768];
        std::snprintf(buf, sizeof(buf),
            "{\"ok\":false,\"feature\":\"mux_handshake\",\"socket\":\"%s\",\"handshake\":\"%s\",\"detail\":\"mux handshake failed\"}",
            path.c_str(), hs ? hs : "null");
        return env->NewStringUTF(buf);
    }
    std::string pairPath = path + ".pairing";
    std::string res = do_pair_via_idevice(path, pairPath);
    return env->NewStringUTF(res.c_str());
}

JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativePairExternal(JNIEnv *env, jclass, jstring socketPath) {
    std::string path = from_jstring(env, socketPath);
    if (path.empty()) path = "/var/run/usbmuxd";
    PLOG("using external usbmuxd socket: %s", path.c_str());
    std::string pairPath = path + ".pairing";
    std::string res = do_pair_via_idevice(path, pairPath);
    return env->NewStringUTF(res.c_str());
}
JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativeSign(
        JNIEnv *env, jclass, jstring ipa, jstring cert, jstring prov, jstring key) {
    std::string i = from_jstring(env, ipa);
    std::string c = from_jstring(env, cert);
    std::string p = from_jstring(env, prov);
    std::string k = from_jstring(env, key);
    return to_jstring(env, sideload_sign(i.c_str(), c.c_str(), p.c_str(), k.c_str()));
}
JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativeInstall(JNIEnv *env, jclass, jstring ipa) {
    std::string i = from_jstring(env, ipa);
    return to_jstring(env, sideload_install(i.c_str()));
}
JNIEXPORT void JNICALL
Java_com_opencode_sideload_NativeBridge_nativeAbort(JNIEnv *, jclass) {
    sideload_abort();
}

} // extern "C"
