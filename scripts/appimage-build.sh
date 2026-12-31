#!/usr/bin/env bash
set -euo pipefail

deb="$(realpath "${1:?Expected path to the QShell amd64 DEB}")"
[[ "$(dpkg-deb -f "$deb" Architecture)" == amd64 && "$(uname -m)" == x86_64 ]] || {
    echo 'AppImage packaging requires an amd64 DEB and x86_64 host' >&2
    exit 1
}
version="$(dpkg-deb -f "$deb" Version)"
output="$(dirname "$deb")/qshell-$version-x86_64.AppImage"
workDir="$(mktemp -d)"
trap 'rm -rf "$workDir"' EXIT
cd "$workDir"

download() {
    local file="${1##*/}"
    curl -fsSL --retry 3 "https://github.com/$1" -o "$file"
    echo "$2  $file" | sha256sum --check
}

download linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-x86_64.AppImage \
    c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
download linuxdeploy/linuxdeploy-plugin-qt/releases/download/1-alpha-20250213-1/linuxdeploy-plugin-qt-x86_64.AppImage \
    15106be885c1c48a021198e7e1e9a48ce9d02a86dd0a1848f00bdbf3c1c92724
download AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
    2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d
chmod +x linuxdeploy*.AppImage

dpkg-deb -x "$deb" AppDir
export APPIMAGE_EXTRACT_AND_RUN=1
export QMAKE=/usr/bin/qmake6
export EXTRA_PLATFORM_PLUGINS='libqoffscreen.so;libqwayland-generic.so;libqwayland-egl.so'
# Qt loads these Wayland plugins dynamically after selecting the platform.
plugins="$("$QMAKE" -query QT_INSTALL_PLUGINS)"
mkdir -p AppDir/usr/plugins
cp -r "$plugins"/wayland-{decoration-client,graphics-integration-client,shell-integration} AppDir/usr/plugins/
export LDAI_RUNTIME_FILE="$workDir/runtime-x86_64"
export LINUXDEPLOY_OUTPUT_VERSION="$version"
export LDAI_OUTPUT="$workDir/qshell.AppImage"
# Qt loads libssl dynamically. Ship the version matching libssh2's libcrypto.
./linuxdeploy-x86_64.AppImage --appdir AppDir \
    --library /usr/lib/x86_64-linux-gnu/libssl.so.3 \
    --deploy-deps-only AppDir/usr/plugins/wayland-decoration-client \
    --deploy-deps-only AppDir/usr/plugins/wayland-graphics-integration-client \
    --deploy-deps-only AppDir/usr/plugins/wayland-shell-integration \
    --plugin qt --output appimage

test -x AppDir/usr/bin/qsession
test -f AppDir/usr/lib/libssl.so.3
test -f AppDir/usr/share/qshell/docs/index.html
QT_QPA_PLATFORM=offscreen "$LDAI_OUTPUT" --version | grep -Fx "qshell $version"
mv "$LDAI_OUTPUT" "$output"
echo "Created $output"
