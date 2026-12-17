#!/usr/bin/env bash
set -euo pipefail
# Builds usbmuxd (libimobiledevice) for aarch64-linux-android (bionic) using NDK.
# Output: $OUT_DIR/usbmuxd

NDK="${NDK:-$ANDROID_NDK_HOME}"
API="${API:-26}"
HOST_TAG="${HOST_TAG:-linux-x86_64}"
TOOLCHAIN="$NDK/toolchains/llvm/prebuilt/$HOST_TAG"
TARGET=aarch64-linux-android
CC="$TOOLCHAIN/bin/${TARGET}${API}-clang"
CXX="$TOOLCHAIN/bin/${TARGET}${API}-clang++"
AR="$TOOLCHAIN/bin/llvm-ar"
RANLIB="$TOOLCHAIN/bin/llvm-ranlib"
STRIP="$TOOLCHAIN/bin/llvm-strip"
SYSROOT="$TOOLCHAIN/sysroot"

WORK="${WORK:-$PWD/build-android}"
PREFIX="$WORK/prefix"
OUT_DIR="${OUT_DIR:-$PWD/out}"
mkdir -p "$WORK" "$PREFIX" "$OUT_DIR"

export PATH="$TOOLCHAIN/bin:$PATH"
export CC CXX AR RANLIB STRIP
export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig"
export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig"
export CFLAGS="-O2 -fPIC --sysroot=$SYSROOT"
export CXXFLAGS="$CFLAGS"
export LDFLAGS="--sysroot=$SYSROOT"

build_libplist() {
  cd "$WORK"
  if [ ! -d libplist ]; then git clone --depth 1 https://github.com/libimobiledevice/libplist.git; fi
  cd libplist
  git clean -xfd || true
  NOCONFIGURE=1 ./autogen.sh
  ./configure --host=$TARGET --prefix="$PREFIX" --without-cython --enable-static --disable-shared
  make -j$(nproc)
  make install
}

build_glue() {
  cd "$WORK"
  if [ ! -d libimobiledevice-glue ]; then git clone --depth 1 https://github.com/libimobiledevice/libimobiledevice-glue.git; fi
  cd libimobiledevice-glue
  git clean -xfd || true
  NOCONFIGURE=1 ./autogen.sh
  ./configure --host=$TARGET --prefix="$PREFIX" --enable-static --disable-shared
  make -j$(nproc)
  make install
}

build_libusb() {
  cd "$WORK"
  if [ ! -d libusb ]; then git clone --depth 1 --branch v1.0.27 https://github.com/libusb/libusb.git; fi
  cd libusb
  git clean -xfd || true
  NOCONFIGURE=1 ./autogen.sh
  ./configure --host=$TARGET --prefix="$PREFIX" --enable-static --disable-shared --disable-udev
  make -j$(nproc)
  make install
}

build_usbmuxd() {
  cd "$WORK"
  if [ ! -d usbmuxd ]; then git clone --depth 1 https://github.com/libimobiledevice/usbmuxd.git; fi
  cd usbmuxd
  git clean -xfd || true
  sed -i 's/-lpthread//g' src/Makefile.am configure.ac || true
  # preflight needs libimobiledevice; we don't need it for basic muxd.
  sed -i 's/as_fn_error.*preflight worker support requested but libimobiledevice could not be found.*/enable_preflight=no; echo "preflight disabled (no libimobiledevice)"/' configure.ac || true
  NOCONFIGURE=1 ./autogen.sh
  ./configure --host=$TARGET --prefix="$PREFIX" --enable-static --disable-shared \
    --without-systemd --without-preflight --with-udevrulesdir="$PREFIX/udev" || \
  ./configure --host=$TARGET --prefix="$PREFIX" --enable-static --disable-shared \
    --without-systemd --with-udevrulesdir="$PREFIX/udev"
  make -j$(nproc) || true
  # Link manually if autotools chokes on android specifics.
  if [ ! -f src/usbmuxd ]; then
    echo "autotools build failed, trying manual link..."
    SRCS=$(ls $WORK/usbmuxd/src/*.c | grep -v 'preflight' || ls $WORK/usbmuxd/src/*.c)
    $CC $CFLAGS -I"$PREFIX/include" -I"$WORK/usbmuxd/src" -I"$WORK/usbmuxd" \
      $SRCS \
      "$PREFIX/lib/libimobiledevice-glue-1.0.a" "$PREFIX/lib/libplist-2.0.a" "$PREFIX/lib/libusb-1.0.a" \
      -llog -o "$OUT_DIR/usbmuxd" $LDFLAGS
  else
    cp src/usbmuxd "$OUT_DIR/usbmuxd"
  fi
  $STRIP "$OUT_DIR/usbmuxd" || true
  file "$OUT_DIR/usbmuxd" || true
}

build_libusb
build_libplist
build_glue
build_usbmuxd
echo "DONE: $OUT_DIR/usbmuxd"
