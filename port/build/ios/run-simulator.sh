#!/bin/bash
# Starts the simulator build and shows what came of it: run-simulator.sh APP
# First the setup screen, then the game itself (without its data, unless Documents holds it).
set -u
app=$1 id=io.github.halo3odst.ios
work=$(mktemp -d)
device=$(xcrun simctl create odst "iPhone 15 Pro Max") || exit 1
xcrun simctl boot "$device" && xcrun simctl bootstatus "$device" -b > /dev/null
xcrun simctl install "$device" "$app" || exit 1
documents=$(xcrun simctl get_app_container "$device" $id data)/Documents
mkdir -p "$documents"
failed=0

attempt() { # NAME SECONDS ARGUMENT...
    local name=$1 seconds=$2
    shift 2
    echo "=== $name"
    touch "$work/started"
    xcrun simctl launch "$device" $id "$@" || failed=1
    sleep "$seconds"
    if xcrun simctl spawn "$device" launchctl list | grep -q "$id"; then
        echo "$name: still running after $seconds s"
    else
        echo "$name: ENDED"
        failed=1
    fi
    xcrun simctl io "$device" screenshot "$work/$name.png" > /dev/null 2>&1
    sips -Z 1000 -s format jpeg -s formatOptions 60 "$work/$name.png" --out "$work/$name.jpg" > /dev/null
    echo "--- picture $name"
    base64 -i "$work/$name.jpg"
    echo "--- end"
    echo "--- odst_log.txt"
    tail -n 400 "$documents/odst_log.txt"
    echo "--- system log"
    xcrun simctl spawn "$device" log show --last 1m --style compact --predicate \
        'process == "Halo3ODST" AND (messageType == error OR messageType == fault OR category CONTAINS[c] "assert")' | tail -n 60 | cut -c1-600
    sleep 5
    find ~/Library/Logs/DiagnosticReports -name 'Halo3ODST*' -newer "$work/started" -exec echo "--- crash {}" \; -exec cat {} \;
    xcrun simctl terminate "$device" $id 2> /dev/null
}

attempt setup 15
attempt game 40 --play
xcrun simctl delete "$device"
exit $failed
