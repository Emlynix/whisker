#!/bin/bash
# Fetches Ninja for Windows into ./.ninja and checks the archive against
# its known hash. For the Windows release runner, which has none; Linux
# takes the system's package.
#
#   bash tools/ninja.sh && PATH="$PWD/.ninja:$PATH" cmake --preset zig-windows
set -euo pipefail

# Unzips $1 into $2. The Windows runner's Git Bash has no unzip.
unzip_to() {
    if command -v unzip >/dev/null; then
        unzip -q "$1" -d "$2"
    else
        powershell.exe -NoProfile -Command "Expand-Archive -LiteralPath '$1' -DestinationPath '$2'"
    fi
}

VERSION=1.12.1
archive=ninja-win.zip
sha=f550fec705b6d6ff58f2db3c374c2277a37691678d6aba463adcbb129108467a

rm -rf .ninja "$archive"
curl -fsSL -o "$archive" "https://github.com/ninja-build/ninja/releases/download/v$VERSION/$archive"
echo "$sha  $archive" | sha256sum -c -

unzip_to "$archive" .ninja
rm "$archive"
.ninja/ninja --version
