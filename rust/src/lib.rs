//! Pure C ABI core of the native sideloader.
//!
//! No dependencies, no host linker needed. Cross-compiled to
//! aarch64-linux-android with the NDK clang, linked into libsideloadjni.so by
//! CMake. The C++ side converts these C strings to jstring.

use std::ffi::{c_char, CStr, CString};

unsafe fn input(ptr: *const c_char) -> String {
    if ptr.is_null() {
        return String::new();
    }
    CStr::from_ptr(ptr).to_string_lossy().into_owned()
}

fn out(value: String) -> *mut c_char {
    CString::new(value.replace('\0', ""))
        .unwrap_or_else(|_| CString::new("{}").unwrap())
        .into_raw()
}

/// Caller must free with `sideload_free`.
#[no_mangle]
pub unsafe extern "C" fn sideload_free(ptr: *mut c_char) {
    if !ptr.is_null() {
        drop(CString::from_raw(ptr));
    }
}

fn status(ok: bool, feature: &str, detail: &str) -> String {
    format!(
        "{{\"ok\":{},\"feature\":\"{}\",\"detail\":\"{}\"}}",
        ok,
        feature,
        detail.replace('"', "\\\"")
    )
}

#[no_mangle]
pub extern "C" fn sideload_init() -> *mut c_char {
    out(status(
        true,
        "init",
        "Rust core linked via NDK; bionic only; no Termux/proot/shell",
    ))
}

#[no_mangle]
pub unsafe extern "C" fn sideload_anisette(url: *const c_char) -> *mut c_char {
    let url = input(url);
    out(format!(
        "{{\"ok\":false,\"feature\":\"anisette\",\"configured_url\":\"{}\",\"detail\":\"omnisette remote v3 not wired yet\"}}",
        url.replace('"', "\\\"")
    ))
}

#[no_mangle]
pub unsafe extern "C" fn sideload_login_start(
    _email: *const c_char,
    _password: *const c_char,
    _url: *const c_char,
) -> *mut c_char {
    out(status(false, "login", "GrandSlam SRP + 2FA not wired yet"))
}

#[no_mangle]
pub unsafe extern "C" fn sideload_two_factor(_code: *const c_char) -> *mut c_char {
    out(status(false, "2fa", "2FA submit not wired yet"))
}

#[no_mangle]
pub extern "C" fn sideload_connect() -> *mut c_char {
    out(status(
        false,
        "connect",
        "in-process usbmux not wired yet; needs root /dev/bus/usb",
    ))
}

#[no_mangle]
pub extern "C" fn sideload_pair() -> *mut c_char {
    out(status(false, "pair", "device pairing/trust not wired yet"))
}

#[no_mangle]
pub unsafe extern "C" fn sideload_sign(
    _ipa: *const c_char,
    _cert: *const c_char,
    _prov: *const c_char,
    _key: *const c_char,
) -> *mut c_char {
    out(status(false, "sign", "apple-codesign-rs not wired yet"))
}

#[no_mangle]
pub unsafe extern "C" fn sideload_install(_ipa: *const c_char) -> *mut c_char {
    out(status(false, "install", "idevice installation_proxy not wired yet"))
}

#[no_mangle]
pub extern "C" fn sideload_abort() {}
