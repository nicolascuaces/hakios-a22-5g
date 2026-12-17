#!/bin/bash
# mk-panvk.sh -- Mesa's Vulkan driver for the Mali (PanVK), Valhall v9 (the Mali-G57 of the A22 5G), built for iOS.
#
# Mesa itself has PanVK for v6, v7 and v10 on: v9 (Valhall with the job manager) is in a fork, JimVulkan/mali-panvk
# (Mesa 27.0-devel, MIT), made for Android's kbase. Here it is built against the kernel's RedwoodMali instead: the
# panfrost backend of the fork's pan_kmod, through the stand-in for libdrm of tools/mesa/redwood-drm -- the same
# requests as the OpenGL driver (tools/mk-mesa.sh) makes. tools/panvk/darwin.patch is what Darwin needs on top:
#   - redwood-drm as libdrm, with the device enumeration Vulkan's runtime does (one platform device, the Mali)
#   - kbase left out (kbase_kmod_none.c: its entry points, never reached), panthor kept, Valhall v9 alone built
#   - the entry points the driver has not linked with dynamic lookup (as Mesa's KosmicKrisp is on macOS)
#
# Needs on this machine: what tools/mk-mesa.sh needs (meson, ninja, the kernel's cross compiler), and for the driver's
# own compiler, built and run here: LLVM and clang, libclc and SPIRV-LLVM-Translator (Arch: pacman -S libclc
# spirv-llvm-translator), glslang.
#
# Output: xnu-deps/build/panvk/out/libvulkan_panfrost.dylib (install name /redwood/lib/libvulkan_panfrost.dylib)
set -e
ROOT=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)
source "$ROOT/xnu-env.sh"
B=$ROOT/xnu-deps/build/panvk
SDK=$THEOS/sdks/iPhoneOS16.5.sdk
CC=$ROOT/xnu-deps/host/bin/xnu-clang
REPO=https://github.com/JimVulkan/mali-panvk
COMMIT=f43437501d8cd8c0733327adaf87d818d86ce64b
# the fork leaves Khronos' beta header out; Darwin's Mesa builds with the beta extensions on
BETA=https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/v1.4.370/include/vulkan/vulkan_beta.h
BETA_SHA256=0c62654a0da40babad2bd198c4424eda678290e475f8e3c3e760dcdb28aba209
mkdir -p "$B/out"
cd "$B"

# the fork at its commit, once
if [ ! -d fork/.git ]; then
	git init -q fork
	git -C fork remote add origin "$REPO"
fi
if [ "$(git -C fork rev-parse HEAD 2>/dev/null)" != "$COMMIT" ]; then
	git -C fork fetch -q --depth 1 origin "$COMMIT"
	git -C fork checkout -q "$COMMIT"
fi

# the tree that is built: the fork with the patch on top, made again when the patch changes
PATCHES=$(cat "$ROOT"/tools/panvk/*.patch | sha256sum | cut -d' ' -f1)
if [ ! -d src-panvk ] || [ "$(cat src-panvk/.redwood-patches 2>/dev/null)" != "$PATCHES" ]; then
	rm -rf src-panvk build-ios
	git -C fork archive --format=tar --prefix=src-panvk/ HEAD | tar xf -
	for p in "$ROOT"/tools/panvk/*.patch; do patch -s --no-backup-if-mismatch -d src-panvk -p1 < "$p"; done
	echo "$PATCHES" > src-panvk/.redwood-patches
fi
[ -f vulkan_beta.h ] || curl -sL --fail -o vulkan_beta.h "$BETA"
echo "$BETA_SHA256  vulkan_beta.h" | sha256sum -c --quiet
cp vulkan_beta.h src-panvk/include/vulkan/vulkan_beta.h
# ours, kept in the repository: always the current ones
rm -rf src-panvk/src/redwood-drm
cp -r "$ROOT/tools/mesa/redwood-drm" src-panvk/src/redwood-drm

if [ ! -x venv/bin/python3 ]; then
	python3 -m venv venv
	venv/bin/pip -q install mako pyyaml packaging
fi
export PATH=$B/venv/bin:$PATH

# 1. the driver's compiler and its precompiled shaders' tools, for this machine
if [ ! -f build-host/build.ninja ]; then
	meson setup build-host fork -Dbuildtype=debugoptimized -Dmesa-clc=enabled -Dprecomp-compiler=enabled \
		-Dvulkan-drivers=panfrost -Dgallium-drivers= -Dplatforms= -Dllvm=enabled -Dgles1=disabled -Dgles2=disabled \
		-Degl=disabled -Dglx=disabled -Dgbm=disabled -Dtools= -Dvideo-codecs= -Dallow-fallback-for=libdrm \
		--force-fallback-for=libdrm,expat,zlib -Dlibdrm:default_library=static > build-host.log
fi
ninja -j4 -C build-host src/compiler/clc/mesa_clc src/compiler/spirv/vtn_bindgen2 src/panfrost/clc/panfrost_compile \
	>> build-host.log
mkdir -p host-bin
cp build-host/src/compiler/clc/mesa_clc build-host/src/compiler/spirv/vtn_bindgen2 \
	build-host/src/panfrost/clc/panfrost_compile host-bin/
export PATH=$B/host-bin:$PATH

# 2. the driver, for iOS: the compiler is the kernel's wrapper (arm64-apple-ios, ld64)
AR=llvm-ar RANLIB=llvm-ranlib STRIP=llvm-strip
command -v llvm-ar >/dev/null || { AR=ar; RANLIB=ranlib; STRIP=strip; }
cat > cross.ini <<INI
[binaries]
c = ['$CC', '-arch', 'arm64', '-isysroot', '$SDK']
cpp = ['$CC++', '-arch', 'arm64', '-isysroot', '$SDK', '-fuse-cxa-atexit']
objc = ['$CC', '-arch', 'arm64', '-isysroot', '$SDK']
ar = '$AR'
ranlib = '$RANLIB'
strip = '$STRIP'
pkg-config = 'false'

[host_machine]
system = 'darwin'
subsystem = 'ios'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'

[properties]
needs_exe_wrapper = true
INI
[ -f build-ios/build.ninja ] || meson setup build-ios src-panvk --cross-file cross.ini --wrap-mode=nofallback \
	--prefix=/redwood --libdir=lib --buildtype=release -Db_ndebug=true \
	-Dplatforms= -Dvulkan-drivers=panfrost -Dgallium-drivers= -Dvulkan-layers= -Dllvm=disabled \
	-Dmesa-clc=system -Dprecomp-compiler=system -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dgles1=disabled \
	-Dgles2=disabled -Dopengl=false -Dzstd=disabled -Dxmlconfig=disabled -Dexpat=disabled -Dvalgrind=disabled \
	-Dlibunwind=disabled -Dlmsensors=disabled -Dperfetto=false -Dbuild-tests=false -Dtools= -Dvideo-codecs= \
	> meson-setup.log
ninja -j4 -C build-ios > ninja.log

$STRIP -x -o out/libvulkan_panfrost.dylib build-ios/src/panfrost/vulkan/libvulkan_panfrost.dylib
install_name_tool -id /redwood/lib/libvulkan_panfrost.dylib out/libvulkan_panfrost.dylib 2>/dev/null ||
	llvm-install-name-tool -id /redwood/lib/libvulkan_panfrost.dylib out/libvulkan_panfrost.dylib
cat "$ROOT"/tools/panvk/*.patch "$ROOT"/tools/mesa/redwood-drm/* "$ROOT"/tools/mesa/redwood-drm/sys/* 2>/dev/null |
	sha256sum > out/built-from
echo "mk-panvk.sh: PanVK (Valhall v9, $COMMIT): $B/out/libvulkan_panfrost.dylib, $(wc -c < out/libvulkan_panfrost.dylib | tr -d ' ') bytes"
