#!/usr/bin/env bash
set -euo pipefail

scriptDir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
projectDir="$(cd -- "${scriptDir}/.." && pwd)"

if [[ -n "${1:-}" ]]; then
    version="$1"
elif version="$(git -C "$projectDir" describe --tags --abbrev=0 2>/dev/null)"; then
    version="${version#[vV]}"
else
    version="1.0.0"
fi
generator="${2:-DEB}"
buildDir="$projectDir/build"
cmakeOptions=()
case "$generator" in
    DEB) ;;
    RPM)
        buildDir="$projectDir/build-fedora"
        cmakeOptions=(-DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib64
                      -DCMAKE_SKIP_INSTALL_RPATH=ON -DCPACK_PACKAGE_RELOCATABLE=OFF
                      -DQSLOG_CLANG_TIDY_ENABLE=OFF)
        ;;
    *) echo "Expected DEB or RPM" >&2; exit 1 ;;
esac
echo "Building $generator version: $version"

cmake -S "$projectDir" -B "$buildDir" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD_REQUIRED=ON -DAPP_VERSION="$version" "${cmakeOptions[@]}"
cmake --build "$buildDir" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}" --target qshell qsession
cpack -G "$generator" --config "$buildDir/CPackConfig.cmake" -B "$buildDir"
