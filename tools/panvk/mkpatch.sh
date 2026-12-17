#!/bin/bash
# Make tools/panvk/darwin.patch again from the tree tools/mk-panvk.sh builds (xnu-deps/build/panvk/src-panvk), after
# changing it there: the files below, against the fork at its commit (xnu-deps/build/panvk/fork). A file changed for
# the first time is added to FILES. (Not a diff of the whole tree: the fork's directory also holds what its own build
# fetched -- libdrm, expat, zlib -- which is not in the archive the tree is made from.)
set -e
ROOT=$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd)
cd "$ROOT/xnu-deps/build/panvk"
FILES="meson.build
src/panfrost/lib/kmod/kbase_kmod_none.c
src/panfrost/lib/kmod/meson.build
src/panfrost/lib/kmod/panfrost_kmod.c
src/panfrost/lib/kmod/pan_kmod.c
src/panfrost/lib/meson.build
src/panfrost/lib/pan_mod.h
src/panfrost/libpan/meson.build
src/panfrost/vulkan/meson.build
src/panfrost/vulkan/panvk_macros.h
src/panfrost/vulkan/panvk_physical_device.c
src/panfrost/vulkan/panvk_instance.c
src/vulkan/runtime/vk_image.c
src/vulkan/runtime/vk_image.h
src/util/cache_ops_aarch64.c
src/util/os_mman.h"
out=$(mktemp)
for f in $FILES; do
	a=fork/$f
	[ -f "$a" ] || a=/dev/null
	diff -uN --label "a/$f" --label "b/$f" "$a" "src-panvk/$f" >> "$out" || true
done
check=$(mktemp -d)
git -C fork archive --format=tar HEAD | tar xf - -C "$check"
patch -s -d "$check" -p1 < "$out"
rm -rf "$check"
mv "$out" "$ROOT/tools/panvk/darwin.patch"
# (the tree already is what the patch makes: mark it so, and mk-panvk.sh does not make it again)
cat "$ROOT"/tools/panvk/*.patch | sha256sum | cut -d' ' -f1 > src-panvk/.redwood-patches
echo "mkpatch.sh: tools/panvk/darwin.patch, $(grep -c '^+++ ' "$ROOT/tools/panvk/darwin.patch") files"
