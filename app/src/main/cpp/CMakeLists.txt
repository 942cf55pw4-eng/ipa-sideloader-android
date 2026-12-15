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

add_library(sideloadjni SHARED sideload_jni.cpp)
# On bionic, pthread/dl/m are part of libc — there are no separate libraries.
# Only liblog is an actual NDK library.
target_link_libraries(sideloadjni sideload_static log)
