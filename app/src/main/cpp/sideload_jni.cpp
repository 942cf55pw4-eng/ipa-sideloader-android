#include <jni.h>

#include <string>

// C ABI exported by the Rust staticlib (rust/src/lib.rs).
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

// Auth bridge (Rust / plume_core) — GrandSlam SRP + 2FA.
char *auth_login(const char *email, const char *password, const char *anisette_json);
char *auth_verify_2fa(const char *code);
char *auth_send_device_2fa();
void auth_string_free(char *ptr);

// Direct USB bridge over the fd from UsbManager (usbdevfs ioctls).
char *usb_bridge_connect(int fd, int iface, int ep_in, int ep_out,
                         int packet_size, int vid, int pid);
void usb_bridge_string_free(char *ptr);
void usb_bridge_close();
}

static jstring to_jstring(JNIEnv *env, char *raw) {
    if (raw == nullptr) {
        return env->NewStringUTF("");
    }
    jstring result = env->NewStringUTF(raw);
    sideload_free(raw);
    return result;
}

static jstring auth_to_jstring(JNIEnv *env, char *raw) {
    if (raw == nullptr) {
        return env->NewStringUTF("");
    }
    jstring result = env->NewStringUTF(raw);
    auth_string_free(raw);
    return result;
}

static std::string from_jstring(JNIEnv *env, jstring value) {
    if (value == nullptr) {
        return std::string();
    }
    const char *chars = env->GetStringUTFChars(value, nullptr);
    std::string result(chars != nullptr ? chars : "");
    if (chars != nullptr) {
        env->ReleaseStringUTFChars(value, chars);
    }
    return result;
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
    if (raw == nullptr) {
        return env->NewStringUTF("{\"ok\":false,\"error\":\"native alloc failed\"}");
    }
    jstring result = env->NewStringUTF(raw);
    usb_bridge_string_free(raw);
    return result;
}

JNIEXPORT jstring JNICALL
Java_com_opencode_sideload_NativeBridge_nativePair(JNIEnv *env, jclass) {
    return to_jstring(env, sideload_pair());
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
