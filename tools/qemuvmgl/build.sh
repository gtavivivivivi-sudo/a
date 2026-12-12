#!/bin/sh
# Build sweetgl.dylib (Mesa virgl + GLES + EAGL frontend + QEMUVM winsys) for iOS 16
# arm64: Mesa static libs from research/mesa-ios (tools/qemuvmgl/mesa-setup.sh,
# after `git apply tools/qemuvmgl/mesa.patch` in research/mesa), ad-hoc signed,
# zero-padded to 64 MiB so the file on the phone keeps one size and can be
# rewritten in place. Adapted from joranv1/ios-sailfish tools/sweetgl/build.sh.
# Needs a Mac (Xcode, meson, ninja): the iOS toolchain is not available on Linux.
set -e
H=$(cd "$(dirname "$0")" && pwd)
R=$H/../..
M=$R/research/mesa
B=$R/research/mesa-ios
[ -n "$DEVELOPER_DIR" ] || export DEVELOPER_DIR=$(xcode-select -p)
LIBS="src/mesa/libmesa.a src/gallium/auxiliary/libgallium.a
	src/gallium/drivers/virgl/libvirgl.a src/gallium/winsys/virgl/common/libvirglcommon.a
	src/compiler/glsl/libglsl.a src/compiler/glsl/glcpp/libglcpp.a src/compiler/nir/libnir.a
	src/compiler/spirv/libvtn.a src/compiler/libcompiler.a
	src/mesa/glapi/glapi/libglapi_bridge.a src/mesa/glapi/shared-glapi/libglapi.a
	src/util/libxmlconfig.a src/util/libmesa_util.a src/util/libmesa_util_simd.a src/util/blake3/libblake3.a
	src/c11/impl/libmesa_util_c11.a"
(cd "$B" && ninja $LIBS)
mkdir -p "$H/out"
nm -g "$B/src/mesa/glapi/glapi/libglapi_bridge.a" > "$H/out/bridge.nm"
CC="xcrun -sdk iphoneos clang -arch arm64 -miphoneos-version-min=16.0"
INC="-I$H -I$M/include -I$M/src -I$M/src/mesa -I$M/src/mapi -I$M/src/gallium/include
	-I$M/src/gallium/auxiliary -I$M/src/gallium/drivers -I$M/src/gallium/winsys -I$M/src/virtio
	-I$B/src -I$B/src/mesa -I$B/src/mapi
	-I$B/src/compiler -I$B/src/compiler/nir -I$B/src/util -I$B/src/util/format
	-I$B/src/gallium/auxiliary -I$M/src/compiler -I$M/src/compiler/nir"
O=$H/out
mkdir -p "$O"
# Mesa's configure-time defines (HAVE_PTHREAD, ...) as the state tracker gets them
python3 -I -c '
import json, shlex, sys
cc = json.load(open(sys.argv[1]))
e = [x for x in cc if x["file"].endswith("state_tracker/st_manager.c")][0]
print("\n".join(shlex.quote(a) for a in shlex.split(e["command"]) if a.startswith("-D")))
' "$B/compile_commands.json" > "$O/mesa-defines.rsp"
python3 -I "$H/gen-dispatch.py" "$H/ios-dispatch.txt" "$M/include" "$O/bridge.nm" "$O/dispatch.c"
for f in sweetgl virgl_qemuvm_winsys qemuvm_sync eagl stubs "$O/dispatch"; do
	case $f in /*) src=$f.c ;; *) src=$H/$f.c ;; esac
	$CC -O2 -Wall -fvisibility=hidden @"$O/mesa-defines.rsp" $INC -I"$H" -c "$src" -o "$O/$(basename "$f").o"
done
printf '_sweetgl_init\n_sweetgl_create\n_sweetgl_make_current\n_sweetgl_destroy\n_sweetgl_selftest\n' > "$O/exports.txt"
xcrun -sdk iphoneos clang++ -arch arm64 -miphoneos-version-min=16.0 -dynamiclib -dead_strip \
	-install_name /usr/lib/sweetgl.dylib -exported_symbols_list "$O/exports.txt" \
	-o "$O/sweetgl.dylib" "$O/sweetgl.o" "$O/virgl_qemuvm_winsys.o" "$O/qemuvm_sync.o" "$O/eagl.o" "$O/stubs.o" "$O/dispatch.o" $(for l in $LIBS; do echo "$B/$l"; done) \
	-framework IOKit -framework CoreFoundation -framework IOSurface -framework OpenGLES -framework CoreGraphics -lobjc -lc++ -lz
codesign -f -s - "$O/sweetgl.dylib"
SIZE=$(stat -f %z "$O/sweetgl.dylib")
[ "$SIZE" -le 67108864 ] || { echo "sweetgl.dylib is $SIZE bytes, over 64 MiB"; exit 1; }
cp "$O/sweetgl.dylib" "$O/sweetgl-unpadded.dylib"
truncate -s 67108864 "$O/sweetgl.dylib"
echo "built $O/sweetgl.dylib ($SIZE bytes, padded to 64 MiB)"
