#!/bin/bash
# Fetches the Zig that compiles the released files into ./.zig and
# checks the archive against the hash published on ziglang.org. For the
# release runners; on your own machine any Zig of this version on PATH
# will do. The zig-* presets look into ./.zig first.
#
#   bash tools/zig.sh && cmake --preset zig-linux
set -euo pipefail
VERSION=0.17.1
case "$(uname -s)" in
    Linux)
        archive="zig-x86_64-linux-$VERSION.tar.xz"
        sha=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a ;;
    *)
        archive="zig-x86_64-windows-$VERSION.zip"
        sha=b03f477a1943673e02aca0f570e8030dffd536ce1f45cbc4d3326ec31159562e ;;
esac

rm -rf .zig .zig-unpacked "$archive"
curl -fsSL -o "$archive" "https://ziglang.org/download/$VERSION/$archive"
echo "$sha  $archive" | sha256sum -c -

mkdir .zig-unpacked
case "$archive" in
    *.zip) unzip -q "$archive" -d .zig-unpacked ;;
    *) tar -xJf "$archive" -C .zig-unpacked ;;
esac
# The archive holds one folder named after itself.
mv .zig-unpacked/* .zig
rmdir .zig-unpacked
rm "$archive"
.zig/zig version
