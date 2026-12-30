# syntax=docker/dockerfile:1

FROM rockylinux:8 AS builder
SHELL ["/bin/bash", "-euo", "pipefail", "-c"]

ENV LANG=C.UTF-8
ENV TOOLSET=gcc-toolset-15
ENV RUSTUP_HOME=/opt/rust/rustup
ENV CARGO_HOME=/opt/rust/cargo
ENV PATH=$CARGO_HOME/bin:/opt/rh/$TOOLSET/root/usr/bin:$PATH
ENV LIBRARY_PATH=/opt/rh/$TOOLSET/root/usr/lib64:/opt/rh/$TOOLSET/root/usr/lib:/usr/local/lib64:/usr/local/lib:/lib64:/lib:/usr/lib64:/usr/lib
ENV LD_LIBRARY_PATH=$LIBRARY_PATH
ENV PKG_CONFIG_PATH=/opt/rh/$TOOLSET/root/usr/lib64/pkgconfig:/opt/rh/$TOOLSET/root/usr/lib/pkgconfig:/usr/local/lib64/pkgconfig:/usr/local/lib/pkgconfig:/usr/local/share/pkgconfig

RUN --mount=type=cache,target=/var/cache/dnf <<EOF
dnf -y upgrade
dnf -y install epel-release
dnf config-manager --set-enabled powertools
dnf -y install cmake autoconf automake libtool pkgconfig make patch git \
	python3.11-pip python3.11-devel gperf flex bison clang-tools-extra \
	lld ccache nasm file which wget perl-open perl-XML-Parser perl-IPC-Cmd \
	perl-Time-Piece \
	xorg-x11-util-macros $TOOLSET-gcc $TOOLSET-gcc-c++ $TOOLSET-binutils \
	$TOOLSET-gdb $TOOLSET-libasan-devel libffi-devel fontconfig-devel \
	freetype-devel libX11-devel wayland-devel alsa-lib-devel \
	pulseaudio-libs-devel mesa-libGL-devel mesa-libEGL-devel mesa-libgbm-devel \
	libdrm-devel vulkan-devel libva-devel libvdpau-devel libselinux-devel \
	libmount-devel systemd-devel glib2-devel gobject-introspection-devel \
	at-spi2-core-devel gtk3-devel
EOF

RUN <<EOF
alternatives --set python3 /usr/bin/python3.11
python3 -m pip install meson ninja
EOF

RUN <<EOF
cat <<CAT > /usr/local/bin/pkg-config
#!/bin/sh
for i in "\$@"; do
	[ "\$i" = "--version" ] && exec /usr/bin/pkg-config "\$i"
done
exec /usr/bin/pkg-config --static "\$@"
CAT
chmod +x /usr/local/bin/pkg-config

CMAKE_ROOT="$(cmake --system-information | sed -n 's/^CMAKE_ROOT "\([^"]*\)"$/\1/p')"
test -n "$CMAKE_ROOT"
sed -i '/CMAKE_${lang}_FLAGS_DEBUG_INIT/s/")/ -O0 {% if LTO %}-fno-lto -fno-use-linker-plugin{% endif %}")/' "$CMAKE_ROOT/Modules/Compiler/GNU.cmake"
for i in EXE SHARED MODULE; do
	sed -i '1i string(APPEND CMAKE_'$i'_LINKER_FLAGS_DEBUG_INIT " -fuse-ld=lld")' "$CMAKE_ROOT/Modules/CMakeCommonLanguageInclude.cmake"
done
sed -i '/CMAKE_EXE_LINKER_FLAGS_INIT/s/")/ -Wl,--exclude-libs,ALL")/' "$CMAKE_ROOT/Modules/CMakeCommonLanguageInclude.cmake"
sed -i '/__gcc_hints/d' "$CMAKE_ROOT/Modules/Compiler/GNU-FindBinUtils.cmake"
sed -i '1i set(_CMAKE_TOOLCHAIN_LOCATION "")' "$CMAKE_ROOT/Modules/CMakeFindBinUtils.cmake"
sed -i 's/NO_DEFAULT_PATH//g; s/PKG_CONFIG_ALLOW_SYSTEM_LIBS/PKG_CONFIG_IS_DUMB/g' "$CMAKE_ROOT/Modules/FindPkgConfig.cmake"
sed -i '/Requires.private: valgrind/d' /usr/lib64/pkgconfig/libdrm.pc
sed -i '/Requires.private: gl/s/gl/opengl glx/' /usr/lib64/pkgconfig/epoxy.pc
sed -i 's/-lharfbuzz//' /usr/lib64/pkgconfig/harfbuzz.pc
sed -i 's/-lpng16//' /usr/lib64/pkgconfig/libpng16.pc

rm /etc/profile.d/ccache.*
echo set debuginfod enabled on > /opt/rh/$TOOLSET/root/etc/gdbinit.d/00-debuginfod.gdb
adduser user
EOF

WORKDIR /usr/src
ENV CC="ccache gcc"
ENV CXX="ccache g++"
ENV AR=gcc-ar
ENV RANLIB=gcc-ranlib
ENV NM=gcc-nm
ENV CFLAGS='{% if DEBUG %}-g -gdwarf64 -gz{% endif %} {% if MINSIZE %}-Os{% else %}-O3{% endif %} {% if LTO %}-flto=auto -ffat-lto-objects{% endif %} -pipe -fPIC -fno-strict-aliasing -fexceptions -fasynchronous-unwind-tables -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer -fhardened -Wno-hardened'
ENV CXXFLAGS=$CFLAGS
ENV LDFLAGS='-static-libstdc++ -static-libgcc -static-libasan -pthread -Wl,--push-state,--no-as-needed,-ldl,--pop-state -Wl,--as-needed -Wl,-z,muldefs'

ENV CCACHE_DIR=/var/cache/ccache
ENV CCACHE_UMASK=002
ENV CCACHE_COMPRESS=1
ENV CCACHE_MAXSIZE=20G

ENV CMAKE_GENERATOR=Ninja
ENV CMAKE_BUILD_TYPE=None
ENV CMAKE_BUILD_PARALLEL_LEVEL='{{ JOBS }}'

ENV CARGO_BUILD_JOBS='{{ JOBS or "default" }}'
ENV CARGO_PROFILE_RELEASE_DEBUG='{% if DEBUG %}full{% else %}none{% endif %}'
ENV CARGO_PROFILE_RELEASE_OPT_LEVEL='{% if MINSIZE %}z{% else %}3{% endif %}'
ENV CARGO_PROFILE_RELEASE_LTO='{% if LTO %}thin{% else %}off{% endif %}'
ENV CARGO_PROFILE_RELEASE_CODEGEN_UNITS=1
ENV CARGO_PROFILE_RELEASE_PANIC=unwind
ENV RUSTFLAGS='{% if DEBUG %}-Cllvm-args=-dwarf64{% endif %}'

ENV SOURCE_DATE_EPOCH=1

RUN <<EOF
git init Implib.so
cd Implib.so
git remote add origin https://github.com/yugr/Implib.so.git
git fetch --depth=1 origin ecf7bb51a92a0fb16834c5b698570ab25f9f1d21
git reset --hard FETCH_HEAD

mkdir build
cd build

implib() {
	LIBFILE=$(basename $1)
	LIBNAME=$(basename $1 .so)
	../implib-gen.py -q "$@"
	gcc $CFLAGS -g0 -c -o $LIBFILE.tramp.o $LIBFILE.tramp.S
	gcc $CFLAGS -c -o $LIBFILE.init.o $LIBFILE.init.c
	ar rcs /usr/local/lib64/$LIBNAME.a $LIBFILE.tramp.o $LIBFILE.init.o
}

implib /usr/lib64/libgtk-3.so
implib /usr/lib64/libgdk-3.so --dlsym-callback=implib_gdk_dlsym
implib /usr/lib64/libgdk_pixbuf-2.0.so
implib /usr/lib64/libvdpau.so
implib /usr/lib64/libva-x11.so
implib /usr/lib64/libva-drm.so
implib /usr/lib64/libva.so
implib /usr/lib64/libEGL.so
implib /usr/lib64/libGLX.so
implib /usr/lib64/libOpenGL.so
implib /usr/lib64/libGL.so
implib /usr/lib64/libdrm.so
implib /usr/lib64/libudev.so
implib /usr/lib64/libwayland-egl.so
implib /usr/lib64/libwayland-cursor.so
implib /usr/lib64/libwayland-client.so
implib /usr/lib64/libwayland-server.so
implib /usr/lib64/libX11-xcb.so
implib /usr/lib64/libX11.so
implib /usr/lib64/libxcb.so

# Implib.so can only intercept functions, while the static libXext,
# libXfixes, libXdamage, libXcomposite, libXrender reference three Xlib
# threading data symbols. Define them with real locks (the always-on
# XInitThreads semantics of libX11 1.8+). The layout is private to this
# implementation: whether the real libX11 interposes these or keeps its
# own copies, each lock implementation only ever sees its own objects.
cat > libX11.locks.c <<'EOF2'
#include <pthread.h>

typedef struct _LockInfoRec {
	pthread_mutex_t mutex;
} LockInfoRec, *LockInfoPtr;

static LockInfoRec GlobalLock = { PTHREAD_MUTEX_INITIALIZER };

static void LockMutex(LockInfoPtr lock) {
	pthread_mutex_lock(&lock->mutex);
}

static void UnlockMutex(LockInfoPtr lock) {
	pthread_mutex_unlock(&lock->mutex);
}

LockInfoPtr _Xglobal_lock = &GlobalLock;
void (*_XLockMutex_fn)(LockInfoPtr) = LockMutex;
void (*_XUnlockMutex_fn)(LockInfoPtr) = UnlockMutex;
EOF2
gcc $CFLAGS -c -o libX11.locks.o libX11.locks.c
ar rs /usr/local/lib64/libX11.a libX11.locks.o

# Qt checks the GdkWindow type of both backends, while GTK
# may be built without one of them.
cat > libgdk-3.dlsym.c <<'EOF2'
#include <dlfcn.h>
#include <string.h>

static unsigned long InvalidType(void) {
	return 0;
}

void *implib_gdk_dlsym(void *handle, const char *name) {
	void *result = dlsym(handle, name);
	if (!result
		&& (!strcmp(name, "gdk_wayland_window_get_type")
			|| !strcmp(name, "gdk_x11_window_get_type"))) {
		return (void*)InvalidType;
	}
	return result;
}
EOF2
gcc $CFLAGS -c -o libgdk-3.dlsym.o libgdk-3.dlsym.c
ar rs /usr/local/lib64/libgdk-3.a libgdk-3.dlsym.o

cd ../..
rm -rf Implib.so
EOF

FROM builder AS patches
RUN <<EOF
git init patches
cd patches
git remote add origin https://github.com/desktop-app/patches.git
git fetch --depth=1 origin af2f9d47a893584f9fbc384c4ad2a59d6166e3fb
git reset --hard FETCH_HEAD
rm -rf .git
EOF

FROM patches AS zlib
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git init zlib
cd zlib
git remote add origin https://github.com/madler/zlib.git
git fetch --depth=1 origin e3dc0a85b7032e98380dec011bc8f2c2ee0d8fca
git reset --hard FETCH_HEAD
git apply ../patches/minizip/*.patch
sed -i 's/Bool/BOOL/;s/ZLIB::ZLIBSTATIC/MINIZIP::minizipstatic/;s/ZLIB::ZLIB/MINIZIP::minizip/' \
	contrib/minizip/minizipConfig.cmake.in
sed -i '/DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"/s@}@}/minizip@' contrib/minizip/CMakeLists.txt
cmake -B build . \
	-DZLIB_BUILD_SHARED=OFF \
	-DZLIB_BUILD_TESTING=OFF \
	-DZLIB_BUILD_MINIZIP=ON \
	-DZLIB_MINIZIP_BUILD_SHARED=OFF \
	-DZLIB_MINIZIP_BUILD_TESTING=OFF
cmake --build build
DESTDIR=/usr/src/zlib-cache cmake --install build
cd ..
rm -rf zlib
EOF

FROM builder AS xz
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b v5.8.5 --depth=1 https://github.com/tukaani-project/xz.git
cd xz
cmake -B build .
cmake --build build
DESTDIR=/usr/src/xz-cache cmake --install build
cd ..
rm -rf xz
EOF

FROM builder AS lcms2
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b lcms2.20 --depth=1 https://github.com/mm2/Little-CMS.git
cd Little-CMS
meson build --buildtype=plain --default-library=static
meson compile -C build
DESTDIR=/usr/src/lcms2-cache meson install -C build
cd ..
rm -rf Little-CMS
EOF

FROM builder AS brotli
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b v1.2.1 --depth=1 https://github.com/google/brotli.git
cd brotli
cmake -B build . -DBUILD_SHARED_LIBS=OFF -DBROTLI_DISABLE_TESTS=ON
cmake --build build
DESTDIR=/usr/src/brotli-cache cmake --install build
cd ..
rm -rf brotli
EOF

FROM builder AS highway
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b 1.4.0 --depth=1 https://github.com/google/highway.git
cd highway
cmake -B build . -DBUILD_TESTING=OFF -DHWY_ENABLE_CONTRIB=OFF -DHWY_ENABLE_EXAMPLES=OFF
cmake --build build
DESTDIR=/usr/src/highway-cache cmake --install build
cd ..
rm -rf highway
EOF

FROM builder AS mozjpeg
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b v4.1.5 --depth=1 https://github.com/mozilla/mozjpeg.git
cd mozjpeg
cmake -B build . \
	-DCMAKE_INSTALL_PREFIX=/usr/local \
	-DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
	-DENABLE_SHARED=OFF \
	-DWITH_JPEG8=ON \
	-DPNG_SUPPORTED=OFF
cmake --build build --parallel
DESTDIR=/usr/src/mozjpeg-cache cmake --install build
cd ..
rm -rf mozjpeg
EOF

FROM patches AS opus
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
curl -sSL -o opus.tar.gz https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz
echo "6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1  opus.tar.gz" | sha256sum -c -
tar -xzf opus.tar.gz
cd opus-1.6.1
find ../patches/opus -type f -name '*.patch' -print0 | sort -z | xargs -r0 git apply
CFLAGS="$CFLAGS -DUSE_WEIGHTS_FILE" cmake -B build . -DOPUS_DRED=ON
cmake --build build
DESTDIR=/usr/src/opus-cache cmake --install build
cd ..
rm -rf opus.tar.gz opus-1.6.1
EOF

FROM builder AS dav1d
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b 1.5.5 --depth=1 https://github.com/videolan/dav1d.git
cd dav1d
meson build \
	--buildtype=plain \
	--default-library=static \
	-Denable_tools=false \
	-Denable_tests=false
meson compile -C build
DESTDIR=/usr/src/dav1d-cache meson install -C build
cd ..
rm -rf dav1d
EOF

FROM builder AS openh264
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b v2.7.0 --depth=1 https://github.com/cisco/openh264.git
cd openh264
meson build --buildtype=plain --default-library=static
meson compile -C build
DESTDIR=/usr/src/openh264-cache meson install -C build
cd ..
rm -rf openh264
EOF

FROM patches AS vpx
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git init libvpx
cd libvpx
git remote add origin https://github.com/webmproject/libvpx.git
git fetch --depth=1 origin 12f3a2ac603e8f10742105519e0cd03c3b8f71dd
git reset --hard FETCH_HEAD
find ../patches/libvpx -type f -name '*.patch' -print0 | sort -z | xargs -r0 git apply
CFLAGS="$CFLAGS -fno-lto" CXXFLAGS="$CXXFLAGS -fno-lto" ./configure \
	--disable-examples \
	--disable-unit-tests \
	--disable-tools \
	--disable-docs \
	--enable-vp8 \
	--enable-vp9 \
	--enable-webm-io \
	--size-limit=4096x4096
make HAVE_GNU_STRIP=no -j$(nproc)
make DESTDIR=/usr/src/vpx-cache install
cd ..
rm -rf libvpx
EOF

FROM patches AS webp
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b v1.6.0 --depth=1 https://github.com/webmproject/libwebp.git
cd libwebp
git apply ../patches/libwebp.patch
cmake -B build . \
	-DWEBP_BUILD_ANIM_UTILS=OFF \
	-DWEBP_BUILD_CWEBP=OFF \
	-DWEBP_BUILD_DWEBP=OFF \
	-DWEBP_BUILD_GIF2WEBP=OFF \
	-DWEBP_BUILD_IMG2WEBP=OFF \
	-DWEBP_BUILD_VWEBP=OFF \
	-DWEBP_BUILD_WEBPMUX=OFF \
	-DWEBP_BUILD_WEBPINFO=OFF \
	-DWEBP_BUILD_EXTRAS=OFF
cmake --build build
DESTDIR=/usr/src/webp-cache cmake --install build
cd ..
rm -rf libwebp
EOF

FROM builder AS avif
COPY --link --from=dav1d /usr/src/dav1d-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b v1.4.2 --depth=1 https://github.com/AOMediaCodec/libavif.git
cd libavif
cmake -B build . -DBUILD_SHARED_LIBS=OFF -DAVIF_CODEC_DAV1D=SYSTEM -DAVIF_LIBYUV=OFF
cmake --build build
DESTDIR=/usr/src/avif-cache cmake --install build
cd ..
rm -rf libavif
EOF

FROM patches AS jxl
COPY --link --from=lcms2 /usr/src/lcms2-cache /
COPY --link --from=brotli /usr/src/brotli-cache /
COPY --link --from=highway /usr/src/highway-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b v0.13.0 --depth=1 https://github.com/libjxl/libjxl.git
cd libjxl
git apply ../patches/libjxl.patch
cmake -B build . \
	-DBUILD_SHARED_LIBS=OFF \
	-DBUILD_TESTING=OFF \
	-DJPEGXL_ENABLE_DEVTOOLS=OFF \
	-DJPEGXL_ENABLE_TOOLS=OFF \
	-DJPEGXL_ENABLE_DOXYGEN=OFF \
	-DJPEGXL_ENABLE_MANPAGES=OFF \
	-DJPEGXL_ENABLE_BENCHMARK=OFF \
	-DJPEGXL_ENABLE_EXAMPLES=OFF \
	-DJPEGXL_ENABLE_JNI=OFF \
	-DJPEGXL_ENABLE_SJPEG=OFF \
	-DJPEGXL_ENABLE_OPENEXR=OFF \
	-DJPEGXL_ENABLE_SKCMS=OFF
cmake --build build
export DESTDIR=/usr/src/jxl-cache
cmake --install build
sed -i 's/-lstdc++//' $DESTDIR/usr/local/lib64/pkgconfig/libjxl*.pc
cd ..
rm -rf libjxl
EOF

FROM builder AS rnnoise
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b v0.2 --depth=1 https://github.com/xiph/rnnoise.git
cd rnnoise
./autogen.sh
./configure --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/rnnoise-cache install
cd ..
rm -rf rnnoise
EOF

FROM builder AS xcb-proto
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b xcb-proto-1.17.0 --depth=1 https://github.com/gitlab-freedesktop-mirrors/xcbproto.git
cd xcbproto
./autogen.sh
make -j$(nproc)
make DESTDIR=/usr/src/xcb-proto-cache install
cd ..
rm -rf xcbproto
EOF

FROM builder AS xcb
COPY --link --from=xcb-proto /usr/src/xcb-proto-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b libxcb-1.17.0 --depth=1 https://github.com/gitlab-freedesktop-mirrors/libxcb.git
cd libxcb
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
export DESTDIR=/usr/src/xcb-cache
make install
rm $DESTDIR/usr/local/lib/{libxcb.{,l}a,pkgconfig/xcb.pc}
cd ..
rm -rf libxcb
EOF

FROM builder AS xcb-wm
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b xcb-util-wm-0.4.2 --depth=1 --recursive --shallow-submodules \
	https://github.com/gitlab-freedesktop-mirrors/libxcb-wm.git
cd libxcb-wm
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xcb-wm-cache install
cd ..
rm -rf libxcb-wm
EOF

FROM builder AS xcb-util
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b xcb-util-0.4.1-gitlab --depth=1 --recursive --shallow-submodules \
	https://github.com/gitlab-freedesktop-mirrors/libxcb-util.git
cd libxcb-util
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xcb-util-cache install
cd ..
rm -rf libxcb-util
EOF

FROM builder AS xcb-image
COPY --link --from=xcb-util /usr/src/xcb-util-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b xcb-util-image-0.4.1-gitlab --depth=1 --recursive --shallow-submodules \
	https://github.com/gitlab-freedesktop-mirrors/libxcb-image.git
cd libxcb-image
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xcb-image-cache install
cd ..
rm -rf libxcb-image
EOF

FROM builder AS xcb-keysyms
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git init libxcb-keysyms
cd libxcb-keysyms
git remote add origin https://github.com/gitlab-freedesktop-mirrors/libxcb-keysyms.git
git fetch --depth=1 origin ef5cb393d27511ba511c68a54f8ff7b9aab4a384
git reset --hard FETCH_HEAD
git submodule update --init --recursive --depth=1
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xcb-keysyms-cache install
cd ..
rm -rf libxcb-keysyms
EOF

FROM builder AS xcb-render-util
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git init libxcb-render-util
cd libxcb-render-util
git remote add origin https://github.com/gitlab-freedesktop-mirrors/libxcb-render-util.git
git fetch --depth=1 origin 5ad9853d6ddcac394d42dd2d4e34436b5db9da39
git reset --hard FETCH_HEAD
git submodule update --init --recursive --depth=1
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xcb-render-util-cache install
cd ..
rm -rf libxcb-render-util
EOF

FROM builder AS xcb-cursor
COPY --link --from=xcb-util /usr/src/xcb-util-cache /
COPY --link --from=xcb-image /usr/src/xcb-image-cache /
COPY --link --from=xcb-render-util /usr/src/xcb-render-util-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git init libxcb-cursor
cd libxcb-cursor
git remote add origin https://github.com/gitlab-freedesktop-mirrors/libxcb-cursor.git
git fetch --depth=1 origin 4929f6051658ba5424b41703a1fb63f9db896065
git reset --hard FETCH_HEAD
git submodule update --init --recursive --depth=1
./autogen.sh \
	--enable-static \
	--disable-shared \
	--with-cursorpath='~/.local/share/icons:~/.icons:/usr/share/icons:/usr/share/pixmaps'
make -j$(nproc)
make DESTDIR=/usr/src/xcb-cursor-cache install
cd ..
rm -rf libxcb-cursor
EOF

FROM builder AS xext
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
curl -fL -o libXext-1.3.6.tar.gz https://www.x.org/releases/individual/lib/libXext-1.3.6.tar.gz
echo "1a0ac5cd792a55d5d465ced8dbf403ed016c8e6d14380c0ea3646c4415496e3d  libXext-1.3.6.tar.gz" | sha256sum -c -
tar -xzf libXext-1.3.6.tar.gz
cd libXext-1.3.6
./configure --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xext-cache install
cd ..
rm -rf libXext-1.3.6 libXext-1.3.6.tar.gz
EOF

FROM builder AS xtst
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b libXtst-1.2.5 --depth=1 https://github.com/gitlab-freedesktop-mirrors/libxtst.git
cd libxtst
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xtst-cache install
cd ..
rm -rf libxtst
EOF

FROM builder AS xfixes
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b libXfixes-5.0.3 --depth=1 https://github.com/gitlab-freedesktop-mirrors/libxfixes.git
cd libxfixes
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xfixes-cache install
cd ..
rm -rf libxfixes
EOF

FROM builder AS xv
COPY --link --from=xext /usr/src/xext-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b libXv-1.0.13 --depth=1 https://github.com/gitlab-freedesktop-mirrors/libxv.git
cd libxv
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xv-cache install
cd ..
rm -rf libxv
EOF

FROM builder AS xrandr
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b libXrandr-1.5.4 --depth=1 https://github.com/gitlab-freedesktop-mirrors/libxrandr.git
cd libxrandr
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xrandr-cache install
cd ..
rm -rf libxrandr
EOF

FROM builder AS xrender
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b libXrender-0.9.12 --depth=1 https://github.com/gitlab-freedesktop-mirrors/libxrender.git
cd libxrender
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xrender-cache install
cd ..
rm -rf libxrender
EOF

FROM builder AS xdamage
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b libXdamage-1.1.6 --depth=1 https://github.com/gitlab-freedesktop-mirrors/libxdamage.git
cd libxdamage
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xdamage-cache install
cd ..
rm -rf libxdamage
EOF

FROM builder AS xcomposite
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b libXcomposite-0.4.6 --depth=1 \
	https://github.com/gitlab-freedesktop-mirrors/libxcomposite.git
cd libxcomposite
./autogen.sh --enable-static --disable-shared
make -j$(nproc)
make DESTDIR=/usr/src/xcomposite-cache install
cd ..
rm -rf libxcomposite
EOF

FROM builder AS nv-codec-headers
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b n12.1.14.0 --depth=1 https://github.com/FFmpeg/nv-codec-headers.git
make -C nv-codec-headers DESTDIR=/usr/src/nv-codec-headers-cache install
rm -rf nv-codec-headers
EOF

FROM patches AS ffmpeg
COPY --link --from=opus /usr/src/opus-cache /
COPY --link --from=openh264 /usr/src/openh264-cache /
COPY --link --from=dav1d /usr/src/dav1d-cache /
COPY --link --from=vpx /usr/src/vpx-cache /
COPY --link --from=xext /usr/src/xext-cache /
COPY --link --from=xv /usr/src/xv-cache /
COPY --link --from=nv-codec-headers /usr/src/nv-codec-headers-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git init FFmpeg
cd FFmpeg
git remote add origin https://github.com/FFmpeg/FFmpeg.git
git fetch --depth=1 origin 6642cd76fc7925f84ae6a00836c11ad6174d6d02
git reset --hard FETCH_HEAD
find ../patches/ffmpeg -type f -name '*.patch' -print0 | sort -z | xargs -r0 git apply
./configure \
	--extra-cflags="-fno-lto" \
	--extra-cxxflags="-fno-lto" \
	--extra-ldflags="-Wl,--push-state,--no-as-needed,-lstdc++,--pop-state" \
	--disable-debug \
	--disable-programs \
	--disable-doc \
	--disable-network \
	--disable-autodetect \
	--disable-everything \
	--disable-iamf \
{%- if MINSIZE %}
	--enable-small \
{%- endif %}
	--enable-libdav1d \
	--enable-libopenh264 \
	--enable-libopus \
	--enable-libvpx \
	--enable-vaapi \
	--enable-vdpau \
	--enable-xlib \
	--enable-libdrm \
	--enable-ffnvcodec \
	--enable-nvdec \
	--enable-protocol=file \
	--enable-hwaccel=av1_vaapi \
	--enable-hwaccel=av1_vdpau \
	--enable-hwaccel=av1_nvdec \
	--enable-hwaccel=h264_vaapi \
	--enable-hwaccel=h264_vdpau \
	--enable-hwaccel=h264_nvdec \
	--enable-hwaccel=hevc_vaapi \
	--enable-hwaccel=hevc_vdpau \
	--enable-hwaccel=hevc_nvdec \
	--enable-hwaccel=mpeg1_vdpau \
	--enable-hwaccel=mpeg1_nvdec \
	--enable-hwaccel=mpeg2_vaapi \
	--enable-hwaccel=mpeg2_vdpau \
	--enable-hwaccel=mpeg2_nvdec \
	--enable-hwaccel=mpeg4_vaapi \
	--enable-hwaccel=mpeg4_vdpau \
	--enable-hwaccel=mpeg4_nvdec \
	--enable-hwaccel=vp8_vaapi \
	--enable-hwaccel=vp8_nvdec \
	--enable-decoder=aac \
	--enable-decoder=aac_fixed \
	--enable-decoder=aac_latm \
	--enable-decoder=aasc \
	--enable-decoder=ac3 \
	--enable-decoder=alac \
	--enable-decoder=av1 \
	--enable-decoder=eac3 \
	--enable-decoder=flac \
	--enable-decoder=gif \
	--enable-decoder=h264 \
	--enable-decoder=hevc \
	--enable-decoder=libdav1d \
	--enable-decoder=libvpx_vp8 \
	--enable-decoder=libvpx_vp9 \
	--enable-decoder=mp1 \
	--enable-decoder=mp1float \
	--enable-decoder=mp2 \
	--enable-decoder=mp2float \
	--enable-decoder=mp3 \
	--enable-decoder=mp3float \
	--enable-decoder=mp3on4 \
	--enable-decoder=mp3on4float \
	--enable-decoder=mpeg1video \
	--enable-decoder=mpeg2video \
	--enable-decoder=mpeg4 \
	--enable-decoder=msmpeg4v2 \
	--enable-decoder=msmpeg4v3 \
	--enable-decoder=opus \
	--enable-decoder=pcm_alaw \
	--enable-decoder=pcm_f32be \
	--enable-decoder=pcm_f32le \
	--enable-decoder=pcm_f64be \
	--enable-decoder=pcm_f64le \
	--enable-decoder=pcm_mulaw \
	--enable-decoder=pcm_s16be \
	--enable-decoder=pcm_s16le \
	--enable-decoder=pcm_s24be \
	--enable-decoder=pcm_s24le \
	--enable-decoder=pcm_s32be \
	--enable-decoder=pcm_s32le \
	--enable-decoder=pcm_s64be \
	--enable-decoder=pcm_s64le \
	--enable-decoder=pcm_s8 \
	--enable-decoder=pcm_u16be \
	--enable-decoder=pcm_u16le \
	--enable-decoder=pcm_u24be \
	--enable-decoder=pcm_u24le \
	--enable-decoder=pcm_u32be \
	--enable-decoder=pcm_u32le \
	--enable-decoder=pcm_u8 \
	--enable-decoder=vorbis \
	--enable-decoder=vp8 \
	--enable-decoder=wavpack \
	--enable-decoder=wmalossless \
	--enable-decoder=wmapro \
	--enable-decoder=wmav1 \
	--enable-decoder=wmav2 \
	--enable-decoder=wmavoice \
	--enable-encoder=aac \
	--enable-encoder=libopenh264 \
	--enable-encoder=libvpx_vp9 \
	--enable-encoder=libopus \
	--enable-encoder=pcm_s16le \
	--enable-filter=atempo \
	--enable-parser=aac \
	--enable-parser=aac_latm \
	--enable-parser=ac3 \
	--enable-parser=flac \
	--enable-parser=gif \
	--enable-parser=h264 \
	--enable-parser=hevc \
	--enable-parser=mpeg4video \
	--enable-parser=mpegaudio \
	--enable-parser=mpegvideo \
	--enable-parser=opus \
	--enable-parser=vorbis \
	--enable-demuxer=aac \
	--enable-demuxer=flac \
	--enable-demuxer=gif \
	--enable-demuxer=matroska \
	--enable-demuxer=mov \
	--enable-demuxer=mp3 \
	--enable-demuxer=ogg \
	--enable-demuxer=wav \
	--enable-muxer=mp4 \
	--enable-muxer=opus \
	--enable-muxer=wav \
	--enable-muxer=webm
make -j$(nproc)
make DESTDIR=/usr/src/ffmpeg-cache install
cd ..
rm -rf ffmpeg
EOF

FROM patches AS heif
COPY --link --from=ffmpeg /usr/src/ffmpeg-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b v1.23.7 --depth=1 https://github.com/strukturag/libheif.git
cd libheif
git apply ../patches/libheif.patch
cmake -B build . \
	-DBUILD_SHARED_LIBS=OFF \
	-DBUILD_DOCUMENTATION=OFF \
	-DBUILD_TESTING=OFF \
	-DENABLE_PLUGIN_LOADING=OFF \
	-DWITH_X265=OFF \
	-DWITH_AOM_DECODER=OFF \
	-DWITH_AOM_ENCODER=OFF \
	-DWITH_X264=OFF \
	-DWITH_OpenH264_DECODER=OFF \
	-DWITH_RAV1E=OFF \
	-DWITH_RAV1E_PLUGIN=OFF \
	-DWITH_SvtEnc=OFF \
	-DWITH_SvtEnc_PLUGIN=OFF \
	-DWITH_DAV1D=OFF \
	-DWITH_LIBDE265=OFF \
	-DWITH_FFMPEG_DECODER=ON \
	-DWITH_GDK_PIXBUF=OFF \
	-DWITH_LIBSHARPYUV=OFF \
	-DWITH_EXAMPLES=OFF
cmake --build build
DESTDIR=/usr/src/heif-cache cmake --install build
cd ..
rm -rf libheif
EOF

FROM builder AS pipewire
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b 0.3.62 --depth=1 https://github.com/PipeWire/pipewire.git
cd pipewire
meson build \
	--buildtype=plain \
	-Dtests=disabled \
	-Dexamples=disabled \
	-Dspa-plugins=disabled \
	-Dsession-managers=
meson compile -C build
DESTDIR=/usr/src/pipewire-cache meson install -C build
cd ..
rm -rf pipewire
EOF

FROM builder AS openal
COPY --link --from=pipewire /usr/src/pipewire-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b 1.25.2 --depth=1 https://github.com/kcat/openal-soft.git
cd openal-soft
cmake -B build . \
	-DCMAKE_DISABLE_FIND_PACKAGE_DBus1=ON \
	-DLIBTYPE:STRING=STATIC \
	-DALSOFT_EXAMPLES=OFF \
	-DALSOFT_UTILS=OFF \
	-DALSOFT_INSTALL_CONFIG=OFF
cmake --build build
DESTDIR=/usr/src/openal-cache cmake --install build
cd ..
rm -rf openal-soft
EOF

FROM builder AS openssl
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b openssl-3.5.10 --depth=1 https://github.com/openssl/openssl.git
cd openssl
sed -i 's/$cmd $cmdflags -c -o/$cmd $cmdflags -g0 -c -o/' Configurations/unix-Makefile.tmpl
./config --openssldir=/etc/ssl no-shared no-tests no-dso
make -j$(nproc)
make DESTDIR=/usr/src/openssl-cache install_sw
cd ..
rm -rf openssl
EOF

FROM builder AS xkbcommon
COPY --link --from=xcb /usr/src/xcb-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git clone -b xkbcommon-1.6.0 --depth=1 https://github.com/xkbcommon/libxkbcommon.git
cd libxkbcommon
meson build \
	--buildtype=plain \
	--default-library=static \
	-Denable-docs=false \
	-Denable-wayland=false \
	-Denable-xkbregistry=false \
	-Dxkb-config-root=/usr/share/X11/xkb \
	-Dxkb-config-extra-path=/etc/xkb \
	-Dx-locale-root=/usr/share/X11/locale
meson compile -C build
DESTDIR=/usr/src/xkbcommon-cache meson install -C build
cd ..
rm -rf libxkbcommon
EOF

FROM patches AS qt
COPY --link --from=zlib /usr/src/zlib-cache /
COPY --link --from=lcms2 /usr/src/lcms2-cache /
COPY --link --from=mozjpeg /usr/src/mozjpeg-cache /
COPY --link --from=webp /usr/src/webp-cache /
COPY --link --from=xcb /usr/src/xcb-cache /
COPY --link --from=xcb-wm /usr/src/xcb-wm-cache /
COPY --link --from=xcb-util /usr/src/xcb-util-cache /
COPY --link --from=xcb-image /usr/src/xcb-image-cache /
COPY --link --from=xcb-keysyms /usr/src/xcb-keysyms-cache /
COPY --link --from=xcb-render-util /usr/src/xcb-render-util-cache /
COPY --link --from=xcb-cursor /usr/src/xcb-cursor-cache /
COPY --link --from=openssl /usr/src/openssl-cache /
COPY --link --from=xkbcommon /usr/src/xkbcommon-cache /

RUN --mount=type=cache,target=/var/cache/ccache <<EOF
QT=6.12.1
git clone -b v$QT --depth=1 https://github.com/qt/qt5.git
cd qt5
git submodule update --init --recursive --depth=1 \
	qtbase qtdeclarative qtwayland qtimageformats qtsvg qtshadertools
find $PWD/../patches/qtbase_$QT -type f -print0 | sort -z | xargs -r0 git -C qtbase apply
find $PWD/../patches/qtsvg_$QT -type f -print0 | sort -z | xargs -r0 git -C qtsvg apply
find $PWD/../patches/qtwayland_$QT -type f -print0 | sort -z | xargs -r0 git -C qtwayland apply
cmake -B build . \
	-DCMAKE_INSTALL_PREFIX=/usr/local \
	-DBUILD_SHARED_LIBS=OFF \
	-DBUILD_WITH_PCH=OFF \
{%- if ASAN %}
	-DFEATURE_sanitize_address=ON \
{%- endif %}
	-DQT_QPA_PLATFORMS="wayland;xcb" \
	-DINPUT_libpng=qt \
	-DINPUT_harfbuzz=qt \
	-DINPUT_pcre=qt \
	-DFEATURE_icu=OFF \
	-DFEATURE_xcb_sm=OFF \
	-DFEATURE_eglfs=OFF \
	-DINPUT_dbus=runtime \
	-DINPUT_openssl=linked
cmake --build build
DESTDIR=/usr/src/qt-cache cmake --install build
cd ..
rm -rf qt5
EOF

FROM builder AS boost
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
curl -fL -o boost_1_92_0.tar.gz https://archives.boost.io/release/1.92.0/source/boost_1_92_0.tar.gz
echo "c4a3b310ddd2472416e091067166b0713be97c63f38c212c484ada022fd296ce  boost_1_92_0.tar.gz" | sha256sum -c -
tar -xf boost_1_92_0.tar.gz
cd boost_1_92_0
./bootstrap.sh --prefix=/usr/src/boost-cache/usr/local --with-libraries=headers
./b2 release link=static cflags="$CFLAGS" cxxflags="$CXXFLAGS" linkflags="$LDFLAGS" -j$(nproc) install
cd ..
rm -rf boost_*
EOF

FROM builder AS breakpad
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git init breakpad
cd breakpad
git remote add origin https://chromium.googlesource.com/breakpad/breakpad.git
git fetch --depth=1 origin 9aebd3d8ef5a246deb2c929b5666aaba160ebce6
git reset --hard FETCH_HEAD
git init src/third_party/lss
cd src/third_party/lss
git remote add origin https://chromium.googlesource.com/linux-syscall-support.git
git fetch --depth=1 origin 29164a80da4d41134950d76d55199ea33fbb9613
git reset --hard FETCH_HEAD
cd ../../..
CFLAGS="$CFLAGS -fno-lto" CXXFLAGS="$CXXFLAGS -fno-lto" ./configure
make -j$(nproc)
make DESTDIR=/usr/src/breakpad-cache install
cd ..
rm -rf breakpad
EOF

FROM builder AS webrtc
COPY --link --from=zlib /usr/src/zlib-cache /
COPY --link --from=mozjpeg /usr/src/mozjpeg-cache /
COPY --link --from=opus /usr/src/opus-cache /
COPY --link --from=openh264 /usr/src/openh264-cache /
COPY --link --from=dav1d /usr/src/dav1d-cache /
COPY --link --from=vpx /usr/src/vpx-cache /
COPY --link --from=ffmpeg /usr/src/ffmpeg-cache /
COPY --link --from=openssl /usr/src/openssl-cache /
COPY --link --from=xext /usr/src/xext-cache /
COPY --link --from=xfixes /usr/src/xfixes-cache /
COPY --link --from=xtst /usr/src/xtst-cache /
COPY --link --from=xrandr /usr/src/xrandr-cache /
COPY --link --from=xrender /usr/src/xrender-cache /
COPY --link --from=xdamage /usr/src/xdamage-cache /
COPY --link --from=xcomposite /usr/src/xcomposite-cache /
COPY --link --from=pipewire /usr/src/pipewire-cache /

# Shallow clone on a specific commit.
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git init tg_owt
cd tg_owt
git remote add origin https://github.com/desktop-app/tg_owt.git
git fetch --depth=1 origin 6ead2b16525ec47a88c5fabce5169c5267577df7
git reset --hard FETCH_HEAD
git submodule update --init --recursive --depth=1
cmake -B build . -DTG_OWT_DLOPEN_PIPEWIRE=ON
cmake --build build
DESTDIR=/usr/src/webrtc-cache cmake --install build
cd ..
rm -rf tg_owt
EOF

FROM builder AS tde2e
COPY --link --from=zlib /usr/src/zlib-cache /
COPY --link --from=openssl /usr/src/openssl-cache /

# Shallow clone on a specific commit.
RUN --mount=type=cache,target=/var/cache/ccache <<EOF
git init tde2e
cd tde2e
git remote add origin https://github.com/tdlib/td.git
git fetch --depth=1 origin 51743dfd01dff6179e2d8f7095729caa4e2222e9
git reset --hard FETCH_HEAD
cmake -B build . -DTD_E2E_ONLY=ON
cmake --build build
DESTDIR=/usr/src/tde2e-cache cmake --install build
cd ..
rm -rf tde2e
EOF

FROM builder AS rust
RUN <<EOF
wget -O rustup-init.sh https://sh.rustup.rs
sh rustup-init.sh -y --no-modify-path --profile minimal --default-toolchain 1.96.1
rm rustup-init.sh
strip --strip-debug $(rustc --print target-libdir)/*.rlib
EOF

FROM patches AS tdesktop_rust
COPY --link --from=rust /opt/rust /opt/rust
RUN --mount=type=cache,target=/opt/rust/cargo/registry --mount=type=cache,target=/var/cache/tdesktop_rust,sharing=locked <<EOF
export DESTDIR=/usr/src/tdesktop_rust-cache
export CARGO_TARGET_DIR=/var/cache/tdesktop_rust
git init tlottie
cd tlottie
git remote add origin https://github.com/dkaraush/tlottie.git
git fetch --depth=1 origin 92df98dc209bc39b1e567ec74a8c86a0af5239de
git reset --hard FETCH_HEAD
cd ..
git init wallet-engine
cd wallet-engine
git remote add origin https://github.com/i582/wallet-engine.git
git fetch --depth=1 origin e59e0d89d7ee90c388bf36e3334c5b276f396697
git reset --hard FETCH_HEAD
git apply ../patches/wallet-engine.patch
cd ..
git init tinyasr
cd tinyasr
git remote add origin https://github.com/dkaraush/tinyasr.git
git sparse-checkout set --cone include src
git fetch --depth=1 --filter=blob:none origin bd8e59900de75a18ce1dc0041d6afb703a53c117
git checkout FETCH_HEAD
cd ..
git init tinylid
cd tinylid
git remote add origin https://github.com/dkaraush/tinylid.git
git fetch --depth=1 origin dc720ee2289ff0cbf5959a888294be1b928ac072
git reset --hard FETCH_HEAD
cd ..
git init tmath
cd tmath
git remote add origin https://github.com/desktop-app/tmath.git
git fetch --depth=1 origin 07d318749f99f6fb876d94191fb816595eb32eb3
git reset --hard FETCH_HEAD
cd ..
git init tmarkdown
cd tmarkdown
git remote add origin https://github.com/desktop-app/tmarkdown.git
git fetch --depth=1 origin dd7cf4866be733acc1e22becc257143f4720c198
git reset --hard FETCH_HEAD
cd ..
# One archive for every Rust library. Each staticlib carries its own copy of
# the Rust standard library, so separate builds define the runtime symbols
# that must stay global twice and the linker refuses the binary.
cargo new --lib --vcs none tdesktop_rust
cd tdesktop_rust
printf 'pub use ::tlottie;\npub use ::wallet_engine;\npub use ::tinyasr;\npub use ::tinylid;\npub use ::tmath_c;\npub use ::tmarkdown_c;\n' > src/lib.rs
cp ../patches/tdesktop_rust/Cargo.toml ../patches/tdesktop_rust/Cargo.lock .
cargo rustc --locked --lib --release \
	--crate-type staticlib --crate-type cdylib \
	-- --print native-static-libs
mkdir -p $DESTDIR/usr/local/lib64 $DESTDIR/usr/local/include/tlottie $DESTDIR/usr/local/include/wallet_engine $DESTDIR/usr/local/include/tinyasr $DESTDIR/usr/local/include/tinylid $DESTDIR/usr/local/include/tmath $DESTDIR/usr/local/include/tmarkdown
cp $CARGO_TARGET_DIR/release/libtdesktop_rust.a $DESTDIR/usr/local/lib64/libtdesktop_rust.a
cp ../tlottie/include/tlottie.h $DESTDIR/usr/local/include/tlottie/tlottie.h
cp ../tinyasr/include/tinyasr.h $DESTDIR/usr/local/include/tinyasr/tinyasr.h
cp ../tinylid/include/tinylid.h $DESTDIR/usr/local/include/tinylid/tinylid.h
cp ../tmath/include/tmath.h $DESTDIR/usr/local/include/tmath/
cp -R ../tmath/replay/. $DESTDIR/usr/local/include/tmath/
cp ../tmarkdown/include/tmarkdown.h $DESTDIR/usr/local/include/tmarkdown/
cargo run --manifest-path ../wallet-engine/bindgen/cpp/bindgen/Cargo.toml --locked -- \
	--library --out-dir $DESTDIR/usr/local/include/wallet_engine \
	$CARGO_TARGET_DIR/release/libtdesktop_rust.so
cd ..
rm -rf tlottie wallet-engine tinyasr tinylid tmath tmarkdown tdesktop_rust
EOF

FROM builder
COPY --link --from=zlib /usr/src/zlib-cache /
COPY --link --from=xz /usr/src/xz-cache /
COPY --link --from=lcms2 /usr/src/lcms2-cache /
COPY --link --from=brotli /usr/src/brotli-cache /
COPY --link --from=highway /usr/src/highway-cache /
COPY --link --from=mozjpeg /usr/src/mozjpeg-cache /
COPY --link --from=opus /usr/src/opus-cache /
COPY --link --from=dav1d /usr/src/dav1d-cache /
COPY --link --from=openh264 /usr/src/openh264-cache /
COPY --link --from=vpx /usr/src/vpx-cache /
COPY --link --from=webp /usr/src/webp-cache /
COPY --link --from=avif /usr/src/avif-cache /
COPY --link --from=heif /usr/src/heif-cache /
COPY --link --from=jxl /usr/src/jxl-cache /
COPY --link --from=rnnoise /usr/src/rnnoise-cache /
COPY --link --from=xcb /usr/src/xcb-cache /
COPY --link --from=xcb-wm /usr/src/xcb-wm-cache /
COPY --link --from=xcb-util /usr/src/xcb-util-cache /
COPY --link --from=xcb-image /usr/src/xcb-image-cache /
COPY --link --from=xcb-keysyms /usr/src/xcb-keysyms-cache /
COPY --link --from=xcb-render-util /usr/src/xcb-render-util-cache /
COPY --link --from=xcb-cursor /usr/src/xcb-cursor-cache /
COPY --link --from=xext /usr/src/xext-cache /
COPY --link --from=xfixes /usr/src/xfixes-cache /
COPY --link --from=xv /usr/src/xv-cache /
COPY --link --from=xtst /usr/src/xtst-cache /
COPY --link --from=xrandr /usr/src/xrandr-cache /
COPY --link --from=xrender /usr/src/xrender-cache /
COPY --link --from=xdamage /usr/src/xdamage-cache /
COPY --link --from=xcomposite /usr/src/xcomposite-cache /
COPY --link --from=ffmpeg /usr/src/ffmpeg-cache /
COPY --link --from=openal /usr/src/openal-cache /
COPY --link --from=openssl /usr/src/openssl-cache /
COPY --link --from=xkbcommon /usr/src/xkbcommon-cache /
COPY --link --from=qt /usr/src/qt-cache /
COPY --link --from=boost /usr/src/boost-cache /
COPY --link --from=breakpad /usr/src/breakpad-cache /
COPY --link --from=webrtc /usr/src/webrtc-cache /
COPY --link --from=tde2e /usr/src/tde2e-cache /
COPY --link --from=tdesktop_rust /usr/src/tdesktop_rust-cache /
COPY --link --from=rust /opt/rust /opt/rust

COPY --link --from=patches /usr/src/patches patches
RUN <<EOF
patch -p1 -d /usr/lib64/gobject-introspection -i $PWD/patches/gobject-introspection.patch
rm -rf patches
EOF

ENV CARGO_HOME=/usr/src/tdesktop/.cargo
ENV CCACHE_DISABLE=true
WORKDIR /usr/src/tdesktop
USER user
VOLUME [ "/usr/src/tdesktop" ]
CMD [ "/usr/src/tdesktop/Telegram/build/docker/centos_env/build.sh" ]
