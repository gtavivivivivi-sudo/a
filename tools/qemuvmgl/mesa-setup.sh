#!/bin/sh
# Configure Mesa (research/mesa, + tools/qemuvmgl/mesa.patch) for iOS 16 arm64:
# gallium virgl + GLES, no window system, no LLVM -> research/mesa-ios.
# Adapted from joranv1/ios-sailfish tools/qemuvmgl/mesa-setup.sh.
set -e
R=$(cd "$(dirname "$0")/../.." && pwd)
[ -n "$DEVELOPER_DIR" ] || export DEVELOPER_DIR=$(xcode-select -p)
H=$R/tools/qemuvmgl
DEV=$DEVELOPER_DIR
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
sed -e "s#@DEV@#$DEV#g" -e "s#@SDK@#$SDK#g" -e "s#@INC@#$H#g" "$H/ios-cross.txt.in" > "$R/research/ios-cross.txt"
cd "$R/research/mesa"
rm -rf ../mesa-ios
meson setup ../mesa-ios --cross-file "$R/research/ios-cross.txt" \
	--buildtype=release -Db_ndebug=true -Ddefault_library=static \
	-Dplatforms= -Degl=disabled -Dglx=disabled -Dgbm=disabled \
	-Dgallium-drivers=virgl -Dvulkan-drivers= \
	-Dllvm=disabled -Dgles1=disabled -Dgles2=enabled -Dopengl=true \
	-Dzstd=disabled -Dzlib=disabled -Dexpat=disabled -Dxmlconfig=disabled \
	-Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled \
	-Dbuild-tests=false -Dshader-cache=disabled -Dperfetto=false \
	-Dgallium-va=disabled -Dgallium-rusticl=false -Dtools= \
	-Dhtml-docs=disabled -Ddisplay-info=disabled -Dteflon=false "$@"
