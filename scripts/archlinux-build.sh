#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname -- "${BASH_SOURCE[0]}")/.."
tag="${1:-}"
if [[ -n "$tag" && ! "$tag" =~ ^[Vv][0-9]+(\.[0-9]+){2}$ ]]; then
    echo 'Expected a release tag such as V1.2.3' >&2
    exit 1
fi

mkdir -p build-archlinux
cd build-archlinux
version="${tag:1}"
version="${version:-1.0.0}"
archive="qshell-$version.tar.gz"
source="$archive"
if [[ -n "$tag" ]]; then
    url="https://github.com/qiushao/qshell/archive/refs/tags/$tag.tar.gz"
    curl -fsSL --retry 3 "$url" -o "$archive"
    if [[ "$(git get-tar-commit-id < <(gzip -dc "$archive"))" != "$(git rev-parse HEAD)" ]]; then
        echo 'Release archive does not match the checked-out commit' >&2
        exit 1
    fi
    source="$archive::$url"
else
    git -C .. archive --format=tar.gz --prefix="qshell-$version/" -o "$PWD/$archive" HEAD
fi

checksum=$(sha256sum "$archive")
sed -e "s/@VERSION@/$version/" -e "s|@SOURCE@|$source|" -e "s/@SHA256@/${checksum%% *}/" \
    ../packaging/aur/PKGBUILD.in > PKGBUILD
makepkg --printsrcinfo > .SRCINFO
makepkg --force --cleanbuild
if [[ -n "$tag" ]]; then
    makepkg --force --source
fi
