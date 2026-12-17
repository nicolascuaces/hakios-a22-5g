#!/bin/bash
# mk-metal2vk.sh -- Metal over Vulkan for the Mali-G57: the Metal frontend and the metal2vulkan runtime, built for iOS,
# on top of PanVK (tools/mk-panvk.sh).
#
#   Metal.framework -> RedwoodVkMetal.bundle (userland/src/vkmetal/, ours: discovery on IOAcceleratorES)
#     -> NativeBridgeMetalFrontend.mm (the Metal object model; Dracen-W/MaliMetal, from UniXNU/AdrenoMetal)
#     -> NativeMetalObjects.rs + metal2vulkan (Rust: Metal objects and shaders over Vulkan)
#     -> libvulkan_panfrost.dylib (PanVK, Valhall v9) -> redwood-drm -> RedwoodMali
#
# Nothing of them is kept in this repository: they are fetched at the commits below and built here, as Mesa is.
#   UniXNU/AdrenoMetal   MIT                                     the bridge (NativeMetalObjects.rs) and its patches
#   steelbrain/metal2vulkan  GPL-2.0-or-later OR LGPL-3.0-or-later  the runtime and shader translator
#   Dracen-W/MaliMetal   GPL-2.0-only                            the frontend as fixed for iOS 16, a metal2vulkan patch
# The bundle built from them carries those licences; it is not committed, only made on this machine.
#
# Needs: rustup with the aarch64-apple-ios target (rustup target add aarch64-apple-ios), llvm-as, and what
# tools/mk-panvk.sh needs.
#
# Output: xnu-deps/build/metal2vk/out/RedwoodVkMetal (the bundle's executable; userland/build.sh VKMETAL=1 makes
# lib/RedwoodVkMetal.bundle of it) and out/vkmetal_examples.air (the runtime's example library, for bin/vkmetal_test)
set -e
ROOT=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)
source "$ROOT/xnu-env.sh"
B=$ROOT/xnu-deps/build/metal2vk
SDK=$THEOS/sdks/iPhoneOS16.5.sdk
CC=$ROOT/xnu-deps/host/bin/xnu-clang
mkdir -p "$B/out"
cd "$B"

fetch() { # directory repository commit
	if [ ! -d "$1/.git" ]; then
		git init -q "$1"
		git -C "$1" remote add origin "$2"
	fi
	if [ "$(git -C "$1" rev-parse HEAD 2>/dev/null)" != "$3" ]; then
		git -C "$1" fetch -q --depth 1 origin "$3"
		git -C "$1" checkout -q -f "$3"
		git -C "$1" clean -qfdx
	fi
}
fetch adrenometal https://github.com/UniXNU/AdrenoMetal cc0a4e8e57d20f4a4698753c2530875f2b10c0ca
fetch malimetal https://github.com/Dracen-W/MaliMetal 2c5840d3bcd362c18a70868f2f7f84d5cef356bf
fetch metal2vulkan https://github.com/steelbrain/metal2vulkan 46e7cc96a284150bdf19b4a6a7890b0a8bc0ef71

# metal2vulkan, patched once (a clean checkout): AdrenoMetal's 0063 (its runtime on this commit; 0064 is for macOS),
# MaliMetal's 0001 (iOS: shadow merges on the GPU, not by the CPU over memory another process may unmap), and the
# read_pages() fallback this commit lacks for iOS
if [ -z "$(git -C metal2vulkan status --porcelain)" ]; then
	git -C metal2vulkan apply "$B/adrenometal/bridge/patches/0063-main-optimizations-on-development-46e7cc96.patch"
	git -C metal2vulkan apply "$B/malimetal/patches/metal2vulkan/0001-ios-disable-host-shadow-splice.patch"
	cat >> metal2vulkan/crates/metal2vulkan-runtime/src/copied.rs <<'RS'

#[cfg(not(any(target_os = "linux", target_os = "macos")))]
pub(crate) fn read_pages(_pages: NonNull<u8>, _into: &mut [u8]) -> bool {
    false
}
RS
fi

# 1. the Rust runtime: AdrenoMetal's bridge over metal2vulkan, a static library for aarch64-apple-ios
LLVM_AS=$(command -v llvm-as)
W=$B/bridge
mkdir -p "$W"
fixtures=$B/metal2vulkan/crates/metal2vulkan-validation/fixtures/public
"$LLVM_AS" -o "$W/runtime_examples.air" "$fixtures/examples/runtime_examples.ll"
"$LLVM_AS" -o "$W/function_constant.air" "$fixtures/kernel_function_constant_gate_fold.ll"
"$LLVM_AS" -o "$W/scanout_convert.air" "$B/adrenometal/shaders/scanout_convert.ll"
cat > "$W/Cargo.toml" <<TOML
[package]
name = "redwood-metal-bridge"
version = "0.1.0"
edition = "2024"

[workspace]

[lib]
crate-type = ["staticlib"]
path = "$B/adrenometal/bridge/NativeMetalBridge.rs"

[dependencies]
metal2vulkan = { path = "$B/metal2vulkan/crates/metal2vulkan", features = ["ash"] }
metal2vulkan-runtime = { path = "$B/metal2vulkan/crates/metal2vulkan-runtime" }
libc = "0.2"
sha2 = { version = "0.10", features = ["asm"] }

[profile.release]
# (the boot partition is 32 MiB and the image is near it: the runtime is built for size, as MaliMetal's is)
opt-level = "s"
panic = "abort"
debug = "line-tables-only"   # (stripped from the bundle; kept in out/RedwoodVkMetal.dSYM for a crash's lines)
strip = false
lto = "fat"
codegen-units = 1
TOML
# (C and assembly a crate builds for the phone go through the kernel's compiler wrapper, against the iOS 16.5 SDK)
export CC_aarch64_apple_ios="$CC" CFLAGS_aarch64_apple_ios="-arch arm64 -isysroot $SDK -miphoneos-version-min=16.0"
export AR_aarch64_apple_ios=$(command -v llvm-ar || echo ar) SDKROOT=$SDK IPHONEOS_DEPLOYMENT_TARGET=16.0
# (what the bridge takes in at compile time: its identity, and the AIR it carries)
export NMB_COMPONENT_ID=$(git -C adrenometal rev-parse HEAD)
export NMB_RUNTIME_ID=$(printf '%s:%s' "$(git -C metal2vulkan rev-parse HEAD)" "$NMB_COMPONENT_ID" | sha256sum | cut -c1-32)
export NMB_FIXTURE_AIR=$W/runtime_examples.air NMB_FC_AIR=$W/function_constant.air NMB_SCANOUT_AIR=$W/scanout_convert.air
cargo build --release --manifest-path "$W/Cargo.toml" --target aarch64-apple-ios --target-dir "$W/target" \
	> "$B/bridge.log" 2>&1 || { tail -40 "$B/bridge.log"; exit 1; }
cp "$W/target/aarch64-apple-ios/release/libredwood_metal_bridge.a" out/
cp "$W/runtime_examples.air" out/vkmetal_examples.air

# 2. the bundle's executable: our plug-in (userland/src/vkmetal), the frontend (MaliMetal's, as fixed for iOS 16), the
# runtime; its principal class RedwoodVkMetalDevice
F=$B/malimetal/src
"$CC++" -arch arm64 -isysroot "$SDK" -miphoneos-version-min=16.0 -Os -gline-tables-only -std=c++17 -fobjc-arc \
	-Wno-deprecated-declarations -Wno-unused-parameter -bundle \
	-I"$F" -I"$F/frontend" -I"$F/bridge" \
	-include "$ROOT/userland/src/vkmetal/ios16_sdk.h" -x objective-c++ "$ROOT/userland/src/vkmetal/redwoodvkmetal.mm" "$F/frontend/NativeBridgeMetalFrontend.mm" \
	-x none out/libredwood_metal_bridge.a \
	-Wl,-dead_strip -lobjc -lc++ -framework Foundation -framework Metal -framework IOSurface -framework IOKit \
	-framework CoreFoundation -o out/RedwoodVkMetal > "$B/bundle.log" 2>&1 || { grep -E "error|undefined" -A3 "$B/bundle.log" | head -60; exit 1; }
cp out/RedwoodVkMetal out/RedwoodVkMetal.symbols   # (unstripped: llvm-symbolizer for a crash's image+offset)
rm -rf out/RedwoodVkMetal.dSYM; (dsymutil out/RedwoodVkMetal.symbols -o out/RedwoodVkMetal.dSYM 2>/dev/null || llvm-dsymutil out/RedwoodVkMetal.symbols -o out/RedwoodVkMetal.dSYM) > /dev/null 2>&1 || true
llvm-strip -S -x out/RedwoodVkMetal 2>/dev/null || strip -S -x out/RedwoodVkMetal
echo "mk-metal2vk.sh: $B/out/RedwoodVkMetal, $(wc -c < out/RedwoodVkMetal | tr -d ' ') bytes"
