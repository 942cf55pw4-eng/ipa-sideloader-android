package com.opencode.sideload

/**
 * JNI bridge. Every native entry point returns a JSON string so the UI can
 * render errors/codes uniformly and logcat stays readable.
 *
 * The native side is a Rust cdylib (`libsideload.so`) cross-compiled with the
 * Android NDK toolchain — no Termux, no proot, no Runtime.exec("sh").
 */
object NativeBridge {
    init {
        System.loadLibrary("sideloadjni")
    }

    external fun nativeInit(): String
    external fun nativeAnisette(url: String): String
    /** anisetteJson comes from AnisetteProvider.headers() (SideStore v3 server). */
    external fun nativeLoginStart(email: String, password: String, anisetteJson: String): String
    external fun nativeTwoFactor(code: String): String
    /** fd + endpoints come from UsbManager after the permission dialog. */
    external fun nativeConnect(
        fd: Int, iface: Int, epIn: Int, epOut: Int,
        packetSize: Int, vid: Int, pid: Int
    ): String
    /** Root fallback: open /dev/bus/usb node directly (after su chmod). */
    external fun nativeConnectPath(
        path: String, iface: Int, epIn: Int, epOut: Int,
        packetSize: Int, vid: Int, pid: Int
    ): String
    external fun nativePair(socketPath: String): String
    external fun nativePairExternal(socketPath: String): String
    external fun nativeSign(ipaPath: String, certPath: String, provPath: String, keyPath: String): String
    external fun nativeInstall(ipaPath: String): String
    external fun nativeAbort()
}
