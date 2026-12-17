cmake_minimum_required(VERSION 3.22.1)
project(sideloadjni)

# Rust core: cross-compiled separately with
#   cargo build --release --target aarch64-linux-android
# and linked here as a static archive. No glibc, no dynamic Rust dependency.
set(RUST_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../rust")
set(RUST_STATIC "${RUST_ROOT}/target/aarch64-linux-android/release/libsideload.a")

if(NOT EXISTS "${RUST_STATIC}")
    message(FATAL_ERROR
        "Rust staticlib missing: ${RUST_STATIC}\n"
        "Run: cd rust && cargo build --release --target aarch64-linux-android")
endif()

add_library(sideload_static STATIC IMPORTED)
set_target_properties(sideload_static PROPERTIES IMPORTED_LOCATION "${RUST_STATIC}")

# GrandSlam SRP + 2FA bridge (built in CI from Impactor/plume_core).
# Linked as a SHARED library: two Rust staticlibs would each bundle std and
# collide on rust_eh_personality / std::panicking::EMPTY_PANIC.
set(AUTH_SHARED "${RUST_ROOT}/native/arm64-v8a/libauth_bridge.so")
if(NOT EXISTS "${AUTH_SHARED}")
    message(FATAL_ERROR
        "Auth bridge missing: ${AUTH_SHARED}\n"
        "Convert libauth_bridge.a into a .so (see README) and place it there")
endif()
add_library(auth_bridge SHARED IMPORTED)
set_target_properties(auth_bridge PROPERTIES IMPORTED_LOCATION "${AUTH_SHARED}")

add_library(sideloadjni SHARED sideload_jni.cpp usb_bridge.cpp mux_bridge.cpp)
# On bionic, pthread/dl/m are part of libc — there are no separate libraries.
# Only liblog is an actual NDK library.
target_link_libraries(sideloadjni sideload_static auth_bridge log)

# Root helper (bionic executable). Named .so so Gradle packages it into lib/<abi>/
add_executable(usbhelper usb_helper.c)
set_target_properties(usbhelper PROPERTIES OUTPUT_NAME "libusbhelper_exec.so")

