# IPA Sideloader for Android (native, no Termux/proot)

Kotlin + Jetpack Compose UI and a **Rust cdylib** cross-compiled with the Android
NDK. There is no Linux userspace on the device, no `Runtime.exec("sh")`, and no
shelling out to binaries. The native library is a single `libsideload.so` linked
against bionic only.

## Why this stack instead of libimobiledevice + zsign

The original plan (cross-compile glibc libraries under bionic) is the hard way
and contains one fatal design error:

* `UsbDeviceConnection.getFileDescriptor()` is a **device node fd**, not a UNIX
  socket. `libusbmuxd` expects a socket to a running `usbmuxd` daemon which does
  the USB multiplexing. Wrapping bulk transfers in `socketpair()` and handing
  that to libusbmuxd does not work.
* On Android there is no usbmuxd daemon and no root in the stock case.

The reference implementation this project follows is
[claration/impactor](https://github.com/claration/impactor) (MIT, archived
2026-12), which is written in **Rust**:

* `omnisette` — anisette headers. Feature `remote-anisette-v3` talks to a remote
  provider over WebSocket (`https://mac-ani.jkcoxson.com` by default) and needs
  **no proprietary Apple libraries** and no WASM.
* `plume_core::auth` — working GrandSlam SRP login with 2FA: trusted-device
  push, SMS fallback and manual 6-digit code, driven by closures from the UI.
* `idevice` (jkcoxson/idevice) — pure-Rust implementation of the iOS device
  protocol, including `installation_proxy`.
* `apple-codesign-rs` — pure-Rust IPA signing.

Because all of it is Rust, there is no glibc dependency to fix: the cdylib is
linked by NDK clang against bionic. `readelf -d` shows no glibc `NEEDED` entries.

## USB

No root and no daemon required. The app uses `UsbManager.requestPermission()`,
opens `UsbDeviceConnection`, claims the Apple vendor-specific interface with
bulk IN/OUT endpoints and passes the raw fd + endpoints to JNI. The native side
drives `usbdevfs` ioctls (`USBDEVFS_CLAIMINTERFACE`, `USBDEVFS_BULK`) directly
on that fd — no `su`, no shell, no chroot.

The fd/endpoint transport is implemented; the usbmux protocol relay on top of
it (needed by `idevice`) is not wired yet.

## Status (honest)

| Layer | Status |
| --- | --- |
| Gradle/Compose scaffold, SAF → `cacheDir` | implemented |
| Rust staticlib + C++ JNI bridge (`libsideloadjni.so`) | implemented |
| USB permission + fd/bulk transport (`UsbBridge`) | implemented |
| usbmux relay over the USB transport | **not wired yet** |
| Anisette via `ani.sidestore.io` (Kotlin JSON → JNI) | implemented |
| `omnisette` remote anisette v3 | not used (headers fetched in Kotlin) |
| GrandSlam SRP + 2FA | **not wired yet** |
| in-process usbmux over `/dev/bus/usb` | **not wired yet** |
| `idevice` installation_proxy install | **not wired yet** |
| apple-codesign-rs signing | **not wired yet** |

JNI calls for not-yet-wired features return explicit
`{"ok":false,"feature":...,"detail":...}` JSON — they do not pretend to work.

## Build from scratch

Verified on: Windows on ARM64 (ARM64 host, x64-emulated NDK), JDK 17,
AGP 8.7.3, Kotlin 2.0.21, NDK r27c (27.2.12479018), minSdk 26, ABI arm64-v8a.

```powershell
# 1. SDK/NDK
sdkmanager --install "ndk;27.2.12479018"
# or unpack android-ndk-r27c-windows.zip into %ANDROID_HOME%\ndk\27.2.12479018

# 2. Rust target
rustup target add aarch64-linux-android

# 3. Rust core (staticlib; CMake links it into libsideloadjni.so).
#    The linker is supplied via env var so no machine-specific cargo config
#    is checked in (this also makes CI work on x64 Windows runners).
$env:CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER = "$env:ANDROID_HOME\ndk\27.2.12479018\toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android27-clang.cmd"
cd rust
cargo build --release --target aarch64-linux-android
cd ..

# 4. APK (CMake fails fast with a clear message if the Rust archive is missing)
.\gradlew assembleDebug
```

The native layer is built by `app/src/main/cpp/CMakeLists.txt`: it links
`rust/target/aarch64-linux-android/release/libsideload.a` plus `liblog` into
`libsideloadjni.so`. pthread/dl/m are part of bionic libc — there are no
separate `-l` libraries for them. Only arm64-v8a is enabled initially.

## CI

`.github/workflows/build.yml` runs on `windows-latest` for push/PR/manual:
installs NDK + CMake, builds the Rust core, runs `assembleDebug`, checks
`readelf -d` / `nm -D` for non-bionic dependencies, and uploads the APK as an
artifact named `app-debug-arm64`.

Verify linkage:

```powershell
$so='app\build\intermediates\cmake\debug\obj\arm64-v8a\libsideloadjni.so'
& "$env:ANDROID_HOME\ndk\27.2.12479018\toolchains\llvm\prebuilt\windows-x86_64\bin\llvm-readelf.exe" -d $so
& "$env:ANDROID_HOME\ndk\27.2.12479018\toolchains\llvm\prebuilt\windows-x86_64\bin\llvm-nm.exe" -D --undefined-only $so
```

## Warnings

* Non-standard anisette can get an Apple ID flagged or banned. Use a throwaway
  or developer account, and do not reuse a primary personal Apple ID.
* Root is required for the in-process USB bridge. Without root, use
  `UsbManager` + bulk transfers, which is a different code path.
* Many Android phones/OTG setups do not enumerate an iPhone correctly as a
  USB host. The UI log surfaces connect/pair errors instead of hiding them.
* This project is for sideloading IPAs you built or have rights to. It must not
  be used to redistribute third-party IPAs.
