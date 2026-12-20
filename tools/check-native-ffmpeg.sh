#!/usr/bin/env bash
# Reject the pre-patch Wii U address logger before it can stall a media open.
# Inspect only the selected archive's network.o: other objects may legitimately
# use getnameinfo. This is a binary check, not trust in an SDK stamp filename.
set -euo pipefail

archive="${1:-}"
nm_tool="${2:-${NM:-}}"
ar_tool="${3:-${AR:-}}"
devkitppc="${4:-${DEVKITPPC:-}}"
devkitpro="${5:-${DEVKITPRO:-}}"
if [ -z "$devkitppc" ] && [ -n "$devkitpro" ]; then
    devkitppc="$devkitpro/devkitPPC"
fi
if [ -z "$nm_tool" ] || ! command -v "$nm_tool" >/dev/null 2>&1; then
    if [ -n "${devkitppc:-}" ] && [ -x "$devkitppc/bin/powerpc-eabi-nm" ]; then
        nm_tool="$devkitppc/bin/powerpc-eabi-nm"
    else
        nm_tool="powerpc-eabi-nm"
    fi
fi
if [ -z "$ar_tool" ] || ! command -v "$ar_tool" >/dev/null 2>&1; then
    if [ -n "${devkitppc:-}" ] && [ -x "$devkitppc/bin/powerpc-eabi-ar" ]; then
        ar_tool="$devkitppc/bin/powerpc-eabi-ar"
    else
        ar_tool="powerpc-eabi-ar"
    fi
fi
if [[ ! -f "$archive" ]]; then
    echo "FFmpeg check: the selected libavformat.a is missing. Run tools/build-deps.sh ffmpeg." >&2
    exit 1
fi
members="$("$ar_tool" t "$archive")"
count="$(printf '%s\n' "$members" | awk '$0 == "network.o" { n++ } END { print n+0 }')"
if [[ "$count" != 1 ]]; then
    echo "FFmpeg check: expected exactly one network.o in $archive, found $count; cannot verify the network patch." >&2
    exit 1
fi
symbols="$("$nm_tool" -A "$archive")"
if ! printf '%s\n' "$symbols" | awk '
    index($0, ":network.o:") {
        if ($NF == "ff_connect_parallel" && $(NF-1) ~ /^[Tt]$/) found=1
        if ($NF == "getnameinfo" && $(NF-1) == "U") stale=1
    }
    END { exit (!found || stale) ? 1 : 0 }
'; then
    echo "FFmpeg check: network.o is unverified or still imports getnameinfo; rebuild with tools/build-deps.sh ffmpeg (patch 0008)." >&2
    exit 1
fi
echo "FFmpeg network patch verified: $archive"
