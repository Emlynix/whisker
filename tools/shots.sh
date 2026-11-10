#!/bin/bash
# Linux counterpart of shots.ps1: snapshots of a debug build in demo mode
# through the headless GTK Broadway backend (no visible window).
#
#   bash tools/shots.sh <whisker binary> <out dir> <demo data dir>
#
# The demo data dir holds config.txt and stats.txt (see shots.ps1); every
# scene gets its own copy, with the listed config keys replaced.
set -u
bin="$1"; out="$2"; data="$3"
mkdir -p "$out"

shot() { # name, WHISKER_OPEN value, config overrides "key=value"...
    name="$1"; open="$2"; shift 2
    work="$HOME/whisker-shots/$name"
    rm -rf "$work"; mkdir -p "$work"; cp "$data"/* "$work"/
    for kv in "$@"; do sed -i "s|^${kv%%=*}=.*|$kv|" "$work/config.txt"; done
    # broadwayd quits with its last client: one per scene.
    pgrep -x broadwayd > /dev/null || { broadwayd :5 > /dev/null 2>&1 & sleep 1; }
    env=(GDK_BACKEND=broadway BROADWAY_DISPLAY=:5 WHISKER_DEMO=1 WHISKER_DATA="$work" WHISKER_SNAPSHOT="$out/$name.png")
    [ -n "$open" ] && env+=(WHISKER_OPEN="$open")
    env -u WHISKER_OPEN "${env[@]}" timeout 6 "$bin" > /dev/null 2>&1
    [ -f "$out/$name.png" ] && echo "$name" || echo "$name: no snapshot"
}

shot 01-overview ""
shot 02-dpi dpi
shot 14-picker detect
shot 15-picker-list detect-list
shot 16-picker-none detect-none
shot 17-overview-light "" theme=light
shot 18-overview-sk "" lang=sk
shot 19-dpi-ja dpi lang=ja theme=dracula
shot 20-overview-m705 "" device=logitech/auto
