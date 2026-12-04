#!/bin/bash
# Linux counterpart of shots.ps1: snapshots of a debug build in demo mode
# through the headless GTK Broadway backend (no visible window).
#
#   bash tools/shots.sh <whisker binary> <out dir> [now] [only]
#
# `now` is the Unix time the demo data is built around (default: today
# 12:00); pass the same value to compare two builds. `only` keeps the
# scenes whose name contains it. Clicks go in through Broadway's
# websocket (broadway_click.py), at the same window points as shots.ps1.
set -u
bin="$(realpath "$1")"; out="$2"; now="${3:-$(date -d 12:00 +%s)}"; only="${4:-}"
display="${SHOTS_DISPLAY:-5}"
tools="$(dirname "$(realpath "$0")")"
# Settings shows the data path: the same for every run, so one run at a time.
work="$HOME/whisker-shots"
mkdir -p "$out"; out="$(realpath "$out")"

# Same keys and values as New-DemoData in shots.ps1; "key=value"
# arguments replace a key or add it.
demo_data() { # dir, overrides...
    dir="$1"; shift
    mkdir -p "$dir"
    cat > "$dir/config.txt" <<CFG
stages=8,14,22,30,48,50
enabled=63
active=2
polling=500
lighting=1,2,2,0
steady=FF00FF
breathing=FF0000,00FF00,0000FF
colorful=FF0000,00FF00,0000FF,FFFF00,00FFFF,FA00FA,FFFFFF
dpi_colors=FF0000,00FF00,0000FF,00FFFF,FFFF00,FF00FF,FFFFFF,FFFFFF
debounce=12
lod=2
sleep=6
dark_moving=1
buttons=100100,100200,100400,100800,101000,400100
device=whiteshark/lionel
device_usb=
stage=0
setup_asked=1
theme=tokyo
lang=en
ignored_mice=
update_check=0
update_checked=$now
update_skip=
update_notified=
profile=1
profile0.device=whiteshark/lionel
profile1.name=FPS
profile2.name=Desktop
profile2.buttons=100100,100200,100400,101000,100800,400100
profile1.app=game.exe
auto_profiles=1
CFG
    for kv in "$@"; do
        if grep -q "^${kv%%=*}=" "$dir/config.txt"; then
            sed -i "s|^${kv%%=*}=.*|$kv|" "$dir/config.txt"
        else
            echo "$kv" >> "$dir/config.txt"
        fi
    done

    # A week of clicks and a battery sliding from 100 % to 78 %
    # (rounded half to even, as PowerShell's [math]::Round).
    days=("3120 180 95 60 5200 212.40" "2870 150 80 44 4800 190.20" "3410 210 120 70 6100 240.80"
        "2650 140 66 38 4300 175.50" "3300 190 101 55 5600 221.00" "2980 170 90 49 5000 201.70" "1751 30 46 26 3469 35.92")
    : > "$dir/stats.txt"
    for i in 0 1 2 3 4 5 6; do
        echo "day=$(date -d "@$((now + (i - 6) * 86400))" +%F) ${days[$i]}" >> "$dir/stats.txt"
    done
    awk -v now="$now" 'BEGIN { start = now - 6 * 86400
        for (t = start; t <= now - 300; t += 1800) printf "bat=%d %.0f 0\n", t, 100 - 22 * (t - start) / (now - start) }' >> "$dir/stats.txt"
}

# The app is killed when its time is up: a PNG cut off mid-write is
# taken again.
png_whole() {
    tail -c 8 "$1" 2>/dev/null | head -c 4 | grep -qa IEND
}

# name, WHISKER_OPEN value, config overrides "key=value"...; `clicks`
# in the environment: "x,y x,y" window points, clicked in order.
shot() {
    name="$1"; open="$2"; shift 2
    [ -n "$only" ] && [[ "$name" != *"$only"* ]] && return
    for try in 1 2 3; do
        rm -rf "$work/$name"; rm -f "$out/$name.png"
        demo_data "$work/$name" "$@"
        # broadwayd quits with its last client: one per scene.
        pgrep -f "broadwayd :$display" > /dev/null || { (broadwayd ":$display" > /dev/null 2>&1 &); sleep 1; }
        env=(GDK_BACKEND=broadway BROADWAY_DISPLAY=":$display" WHISKER_DEMO=1 WHISKER_DATA="$work/$name" WHISKER_SNAPSHOT="$out/$name.png")
        [ -n "$open" ] && env+=(WHISKER_OPEN="$open")
        env -u WHISKER_OPEN -u DISPLAY -u WAYLAND_DISPLAY "${env[@]}" timeout 7 "$bin" > /dev/null 2>&1 &
        app=$!
        if [ -n "${clicks:-}" ]; then
            sleep 2
            python3 "$tools/broadway_click.py" "$display" $clicks || echo "$name: clicks failed"
        fi
        wait $app
        png_whole "$out/$name.png" && { echo "$name"; return; }
    done
    echo "$name: no snapshot"
}

# Same scenes and names as shots.ps1, then the ones only Linux takes.
nav_dpi=80,88; nav_perf=80,120; nav_light=80,152; nav_buttons=80,184
nav_profiles=80,216; nav_stats=80,248; nav_settings=80,556
shot 01-overview ""
clicks="$nav_dpi" shot 02-dpi ""
clicks="$nav_perf" shot 03-performance ""
clicks="$nav_light" shot 04-lighting ""
clicks="$nav_buttons" shot 05-buttons ""
clicks="$nav_buttons 600,172" shot 06-buttons-action ""
clicks="$nav_buttons 295,107" shot 07-buttons-macros ""
clicks="$nav_stats" shot 08-statistics ""
clicks="$nav_stats 346,105" shot 09-statistics-week ""
clicks="$nav_settings" shot 10-settings-general ""
clicks="$nav_settings 310,107" shot 11-settings-appearance ""
clicks="$nav_settings 392,107" shot 12-settings-mouse ""
clicks="$nav_settings 460,107" shot 13-about ""
shot 14-picker detect
shot 15-picker-list detect-list
shot 16-picker-none detect-none
shot 17-overview-light "" theme=light
shot 18-overview-sk "" lang=sk
clicks="$nav_dpi" shot 19-dpi-ja "" lang=ja theme=dracula
shot 20-overview-m705 "" device=logitech/auto
clicks="$nav_profiles" shot 21-profiles ""
clicks="$nav_profiles 659,148" shot 23-profiles-rename ""
clicks="$nav_profiles 607,400" shot 25-profiles-app ""
clicks="$nav_profiles" shot 26-profiles-sk "" lang=sk
clicks="80,195" shot 40-tui-profiles-sk "" tui=1 lang=sk
clicks="80,326" shot 22-overlay ""
clicks="$nav_settings 490,456" shot 24-settings-language ""
# Text mode: the menu is rows of the grid.
shot 30-tui-overview "" tui=1
clicks="80,123" shot 31-tui-dpi "" tui=1 theme=light
clicks="80,141" shot 32-tui-performance "" tui=1
clicks="80,159" shot 33-tui-lighting "" tui=1
clicks="80,177" shot 34-tui-buttons "" tui=1
clicks="80,213" shot 35-tui-statistics "" tui=1
clicks="80,195" shot 36-tui-profiles "" tui=1
clicks="80,195 417,177" shot 39-tui-profiles-rename "" tui=1
clicks="80,249" shot 37-tui-overlay "" tui=1
clicks="80,555" shot 38-tui-settings "" tui=1

# WHISKER_OPEN and the config only.
shot 41-picker-pick detect-pick
shot 42-picker-search detect-search
shot 43-picker-refetch detect-refetch
shot 44-log log
shot 45-report report
shot 46-report-sent report-sent
shot 47-overview-dark "" theme=dark
shot 48-overview-dracula "" theme=dracula
shot 49-dpi-light dpi theme=light
shot 50-dpi-sk dpi lang=sk
shot 51-overview-ja "" lang=ja
shot 52-picker-ja detect lang=ja
shot 53-report-ja report lang=ja
shot 54-overview-ko "" lang=ko
shot 55-overview-zh "" lang=zh-Hans
shot 56-picker-list-sk detect-list lang=sk
shot 57-log-sk log lang=sk
shot 58-overview-nofx "" fx_texture=0 fx_motion=0
clicks="$nav_stats" shot 59-statistics-ja "" lang=ja
clicks="$nav_settings 310,107" shot 60-appearance-light "" theme=light
shot 61-tui-dpi dpi tui=1
shot 62-tui-overview-sk "" tui=1 lang=sk
shot 63-tui-dpi-ja dpi tui=1 lang=ja
shot 64-tui-picker detect tui=1
shot 65-tui-picker-list detect-list tui=1
shot 66-tui-report report tui=1
shot 67-tui-log log tui=1
shot 68-tui-m705 "" tui=1 device=logitech/auto
rm -rf "$work"
