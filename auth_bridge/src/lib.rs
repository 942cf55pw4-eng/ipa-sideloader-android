//! C ABI bridge over Impactor's plume_core GrandSlam auth.
//!
//! Anisette headers are supplied by the caller (fetched in Kotlin from
//! https://ani.sidestore.io), so no omnisette client / proprietary Apple
//! library is needed here. The API is stepwise because 2FA is interactive.

use std::collections::HashMap;
use std::ffi::{CStr, CString, c_char};
use std::sync::{Mutex, OnceLock};
use std::time::SystemTime;

use omnisette::AnisetteConfiguration;
use plume_core::auth::Account;
use plume_core::auth::anisette_data::AnisetteData;
use tokio::runtime::Runtime;

static RUNTIME: OnceLock<Runtime> = OnceLock::new();
static ACCOUNT: Mutex<Option<Account>> = Mutex::new(None);

fn runtime() -> &'static Runtime {
    RUNTIME.get_or_init(|| Runtime::new().expect("tokio runtime"))
}

unsafe fn arg(ptr: *const c_char) -> String {
    if ptr.is_null() {
        String::new()
    } else {
        unsafe { CStr::from_ptr(ptr) }.to_string_lossy().into_owned()
    }
}

fn out(value: String) -> *mut c_char {
    CString::new(value.replace('\0', ""))
        .unwrap_or_else(|_| CString::new("{\"error\":\"bad string\"}").unwrap())
        .into_raw()
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn auth_string_free(ptr: *mut c_char) {
    if !ptr.is_null() {
        drop(unsafe { CString::from_raw(ptr) });
    }
}

fn err(e: impl std::fmt::Debug) -> *mut c_char {
    out(format!("{{\"error\":\"{:?}\"}}", e))
}

fn with_account<T>(f: impl FnOnce(&mut Account) -> T) -> Result<T, String> {
    let mut guard = ACCOUNT.lock().map_err(|e| e.to_string())?;
    let account = guard.as_mut().ok_or_else(|| "not logged in".to_string())?;
    Ok(f(account))
}

/// Start GrandSlam SRP login. `anisette_json` is the JSON object returned by
/// the anisette server (header name -> value).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn auth_login(
    email: *const c_char,
    password: *const c_char,
    anisette_json: *const c_char,
) -> *mut c_char {
    let email = unsafe { arg(email) };
    let password = unsafe { arg(password) };
    let json = unsafe { arg(anisette_json) };

    let headers: HashMap<String, String> = match serde_json::from_str(&json) {
        Ok(h) => h,
        Err(e) => return err(e),
    };
    let anisette = AnisetteData {
        base_headers: headers,
        generated_at: SystemTime::now(),
        config: AnisetteConfiguration::new(),
    };

    let mut account = match Account::new_with_anisette(anisette) {
        Ok(a) => a,
        Err(e) => return err(e),
    };

    match runtime().block_on(account.login_email_pass(&email, &password)) {
        Ok(state) => {
            match ACCOUNT.lock() {
                Ok(mut guard) => *guard = Some(account),
                Err(e) => return err(e),
            }
            out(format!("{{\"state\":\"{:?}\"}}", state))
        }
        Err(e) => err(e),
    }
}

/// Ask Apple to push the 2FA confirmation to trusted devices.
#[unsafe(no_mangle)]
pub extern "C" fn auth_send_device_2fa() -> *mut c_char {
    match with_account(|a| runtime().block_on(a.send_2fa_to_devices())) {
        Ok(Ok(state)) => out(format!("{{\"state\":\"{:?}\"}}", state)),
        Ok(Err(e)) => err(e),
        Err(e) => err(e),
    }
}

/// Trusted phone numbers for the SMS fallback (Debug string, no serde impl).
#[unsafe(no_mangle)]
pub extern "C" fn auth_get_extras() -> *mut c_char {
    match with_account(|a| runtime().block_on(a.get_auth_extras())) {
        Ok(Ok(extras)) => out(format!(
            "{{\"trusted_phones\":{}}}",
            extras.trusted_phone_numbers.len()
        )),
        Ok(Err(e)) => err(e),
        Err(e) => err(e),
    }
}

/// Submit the 6-digit code from a trusted device.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn auth_verify_2fa(code: *const c_char) -> *mut c_char {
    let code = unsafe { arg(code) };
    match with_account(|a| runtime().block_on(a.verify_2fa(code))) {
        Ok(Ok(state)) => out(format!("{{\"state\":\"{:?}\"}}", state)),
        Ok(Err(e)) => err(e),
        Err(e) => err(e),
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn auth_logout() {
    if let Ok(mut guard) = ACCOUNT.lock() {
        *guard = None;
    }
}
