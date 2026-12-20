#!/usr/bin/env bash
# Builds the patched FFmpeg and SDL2 libraries into deps/install.
# The Makefile puts deps/install before the devkitPro portlibs, so the
# project does not need patched copies installed inside devkitPro.
#
# Usage:
#   tools/build-deps.sh             # build ffmpeg and sdl2 -> deps/install
#   tools/build-deps.sh ffmpeg      # build only ffmpeg
#   tools/build-deps.sh sdl2        # build only sdl2
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="$ROOT/deps"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
if [ "${1:-}" = "--config" ]; then
    shift
    if [ "$#" -lt 6 ]; then
        echo "--config needs DEVKITPRO DEVKITPPC WUT_ROOT TMP TEMP TMPDIR" >&2
        exit 1
    fi
    DEVKITPRO="$1" DEVKITPPC="$2" WUT_ROOT="$3"
    TMP="$4" TEMP="$5" TMPDIR="$6"
    export DEVKITPRO DEVKITPPC WUT_ROOT TMP TEMP TMPDIR
    shift 6
fi
ONLY="${*:-ffmpeg sdl2}"

: "${DEVKITPRO:?DEVKITPRO must be set}"
: "${DEVKITPPC:=$DEVKITPRO/devkitPPC}"
: "${WUT_ROOT:=$DEVKITPRO/wut}"

to_posix() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -u "$1"; else printf '%s' "$1"; fi
}
to_mixed() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1" 2>/dev/null || printf '%s' "$1"; else printf '%s' "$1"; fi
}

# CMake on Windows needs drive-letter paths; shells and the compiler accept them too.
export DEVKITPRO="$(to_mixed "$DEVKITPRO")"
export DEVKITPPC="$(to_mixed "$DEVKITPPC")"
export WUT_ROOT="$(to_mixed "$WUT_ROOT")"

# devkitPro's make does not pass these to recipes on Windows.
if command -v cygpath >/dev/null 2>&1; then
    TMP="${TMP:-$(cygpath -m /tmp)}"
    TEMP="${TEMP:-$TMP}"
    TMPDIR="${TMPDIR:-$TMP}"
fi
make_env=()
for v in TMP TEMP TMPDIR; do
    val="${!v:-}"
    [ -n "$val" ] && make_env+=("$v=$val")
done

DEVKITPRO_POSIX="$(to_posix "$DEVKITPRO")"
DEVKITPPC_POSIX="$(to_posix "$DEVKITPPC")"
for d in "$DEVKITPRO_POSIX/portlibs/ppc/bin" "$DEVKITPRO_POSIX/portlibs/wiiu/bin" \
         "$DEVKITPPC_POSIX/bin" /usr/bin; do
    [ -d "$d" ] && PATH="$d:$PATH"
done
export PATH

PREFIX="$DEPS/install"
FFMPEG_REPO="https://github.com/GaryOderNichts/FFmpeg-wiiu.git"
FFMPEG_REV="24997bdb3e5a3bc666f05e1497b0c102390f9ae0"
# devkitPro's SDL 2.32.10, patched for YUV video and GamePad output.
SDL2_REPO="https://github.com/devkitPro/SDL.git"
SDL2_REV="a8f1e43a4a9d70cbae397433e1a3dd40113679aa"

mkdir -p "$DEPS/src" "$PREFIX"

# Some devkitPro MSYS2 installs ship a git without working HTTPS.
ensure_git() {
    if command -v git >/dev/null 2>&1 && git ls-remote https://github.com/devkitPro/SDL.git HEAD >/dev/null 2>&1; then
        return
    fi
    local g
    for g in /ucrt64/bin/git /mingw64/bin/git /usr/bin/git /bin/git \
             "/c/Program Files/Git/cmd/git" "/c/Program Files/Git/bin/git"; do
        [ -x "$g" ] || continue
        if PATH="$(dirname "$g"):$PATH" git ls-remote https://github.com/devkitPro/SDL.git HEAD >/dev/null 2>&1; then
            export PATH="$(dirname "$g"):$PATH"
            return
        fi
    done
    echo "A git with working https support is required." >&2
    exit 1
}

ensure_cmake() {
    if [ -n "${CMAKE_BIN:-}" ] && "$CMAKE_BIN" --version >/dev/null 2>&1; then
        return
    fi
    CMAKE_BIN=""
    if command -v cmake >/dev/null 2>&1 && cmake --version >/dev/null 2>&1; then
        CMAKE_BIN=cmake
        return
    fi
    local c
    for c in "/c/Program Files/CMake/bin/cmake.exe" "/c/Program Files/CMake/bin/cmake" \
             /ucrt64/bin/cmake.exe /mingw64/bin/cmake.exe /mingw64/bin/cmake \
             /usr/bin/cmake /bin/cmake; do
        [ -x "$c" ] || continue
        if "$c" --version >/dev/null 2>&1; then
            CMAKE_BIN="$c"
            return
        fi
    done
    echo "CMake is required to build SDL2." >&2
    exit 1
}

fetch() { # fetch <dir> <repo> <rev>
    ensure_git
    local dir="$DEPS/src/$1"
    if [ ! -d "$dir/.git" ]; then
        git init -q "$dir"
        git -C "$dir" config core.autocrlf false
        git -C "$dir" remote add origin "$2"
    fi
    if [ "$(git -C "$dir" rev-parse -q --verify HEAD 2>/dev/null || true)" != "$3" ]; then
        git -C "$dir" fetch -q --depth 1 origin "$3"
        git -C "$dir" checkout -q --force FETCH_HEAD
    fi
}

sha1() { if command -v sha1sum >/dev/null; then sha1sum; else shasum; fi; }

# Rebuild when the revision, the build function or the patches change.
stamp_for() { # stamp_for <name> <rev>
    local patches
    patches="$(cat "$ROOT/tools/patches/$1"/*.patch 2>/dev/null | sha1 | cut -c1-12)"
    echo "$PREFIX/.$1-$2-$(declare -f "build_$1" | sha1 | cut -c1-12)-$patches"
}

# Applies tools/patches/<name>/*.patch on a pristine checkout.
apply_patches() { # apply_patches <name> <dir>
    git -C "$2" reset -q --hard
    git -C "$2" clean -fdxq
    local p
    for p in "$ROOT/tools/patches/$1"/*.patch; do
        [ -f "$p" ] || continue
        echo "$1: applying $(basename "$p")"
        git -C "$2" apply "$p"
    done
}

build_ffmpeg() {
    local stamp
    stamp="$(stamp_for ffmpeg "$FFMPEG_REV")"
    [ -f "$stamp" ] && { echo "ffmpeg: up to date"; return; }

    fetch ffmpeg "$FFMPEG_REPO" "$FFMPEG_REV"
    local src="$DEPS/src/ffmpeg"
    apply_patches ffmpeg "$src"
    local build="$DEPS/build/ffmpeg-wiiu"
    rm -rf "$build" && mkdir -p "$build" && cd "$build"

    local arch="-mcpu=750 -meabi -mhard-float"
    local opt="-O3 -fomit-frame-pointer -fno-math-errno -fno-trapping-math"
    local video_decoders="h264_wiiu,h264,hevc,vp8,vp9,mpeg4,mpeg1video,mpeg2video,mjpeg,png"
    video_decoders+=",wmv1,wmv2,wmv3,vc1,msmpeg4v1,msmpeg4v2,msmpeg4v3,h263,h263i,flv,theora,rv10,rv20,rv30,rv40"

    "$src/configure" --prefix="$(to_mixed "$PREFIX")" \
        --enable-cross-compile \
        --cross-prefix="$DEVKITPPC_POSIX/bin/powerpc-eabi-" \
        --arch=ppc --cpu=750 --target-os=none \
        --extra-cflags="-D__WIIU__ $opt $arch -I$WUT_ROOT/include -I$DEVKITPRO/portlibs/wiiu/include -I$DEVKITPRO/portlibs/ppc/include" \
        --extra-cxxflags="-D__WIIU__ $opt $arch" \
        --extra-ldflags="-specs=$WUT_ROOT/share/wut.specs -L$WUT_ROOT/lib -L$DEVKITPRO/portlibs/wiiu/lib -L$DEVKITPRO/portlibs/ppc/lib" \
        --extra-libs="-lmbedtls -lmbedx509 -lmbedcrypto -lz -lwut" \
        --disable-shared --enable-static \
        --disable-runtime-cpudetect \
        --disable-programs --disable-doc --disable-debug \
        --disable-avdevice --disable-avfilter --disable-postproc \
        --disable-everything \
        --enable-version3 \
        --enable-network --enable-mbedtls --enable-zlib \
        --disable-bzlib --disable-iconv --disable-lzma \
        --disable-securetransport --disable-xlib \
        --enable-decoder="$video_decoders" \
        --enable-decoder=aac,aac_latm,ac3,eac3,mp3,mp3float,mp2,flac,vorbis,opus,alac,wavpack \
        --enable-decoder=pcm_s16le,pcm_s16be,pcm_s24le,pcm_s32le,pcm_f32le,pcm_u8,pcm_dvd,dca \
        --enable-decoder=dvdsub \
        --enable-decoder=wmav1,wmav2,wmapro,amrnb,amrwb,ape,cook,mp1,adpcm_ima_wav,adpcm_ms,adpcm_ima_qt,pcm_alaw,pcm_mulaw,pcm_s24be,pcm_s8 \
        --enable-decoder=subrip,srt,ass,ssa,mov_text,webvtt \
        --enable-demuxer=mov,matroska,avi,flv,live_flv,mpegts,mpegps,mpegvideo,hls,h264,hevc,m4v \
        --enable-demuxer=mp3,aac,ac3,eac3,flac,ogg,wav,wv,image2 \
        --enable-demuxer=asf,rm,aiff,ape,amr,amrnb,amrwb,dts,dtshd \
        --enable-demuxer=srt,ass,webvtt,concat \
        --enable-parser=h264,hevc,vp8,vp9,mpeg4video,mpegvideo,aac,aac_latm,ac3,mpegaudio,flac,vorbis,opus,dca,dvdsub,h263,vc1,cook,vp3,rv30,rv40 \
        --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,aac_adtstoasc,extract_extradata \
        --enable-protocol=file,http,https,tcp,tls,hls,crypto,httpproxy,data,rtmp,rtmps

    make -j"$JOBS" ${make_env[@]+"${make_env[@]}"}
    make install ${make_env[@]+"${make_env[@]}"}
    rm -f "$PREFIX"/.ffmpeg-*
    touch "$stamp"
}

# Copy the add-on headers next to the patched SDL2 headers. Those headers
# include "SDL.h" from their own folder, so without the copy they would pull
# the devkitPro SDL2 headers instead of the patched ones.
install_sdl2_companion_headers() {
    local src="$DEVKITPRO_POSIX/portlibs/wiiu/include/SDL2"
    local dst="$PREFIX/include/SDL2"
    local h
    mkdir -p "$dst"
    for h in SDL_image.h SDL_mixer.h SDL_ttf.h SDL2_imageFilter.h; do
        [ -f "$src/$h" ] || continue
        if [ ! -f "$dst/$h" ] || ! cmp -s "$src/$h" "$dst/$h"; then
            cp -f "$src/$h" "$dst/$h"
        fi
    done
    return 0
}

# SDL2 with NV12 and IYUV textures in the Wii U renderer (bicubic ones for
# SDL_ScaleModeBest), and a 1280x720 GamePad copy of a 1080p window.
build_sdl2() {
    install_sdl2_companion_headers
    local stamp
    stamp="$(stamp_for sdl2 "$SDL2_REV")"
    [ -f "$stamp" ] && { echo "sdl2: up to date"; return; }

    fetch sdl2 "$SDL2_REPO" "$SDL2_REV"
    apply_patches sdl2 "$DEPS/src/sdl2"
    ensure_cmake
    local build="$DEPS/build/sdl2-wiiu"
    rm -rf "$build"
    local gen=()
    if command -v cygpath >/dev/null 2>&1; then
        gen=(-G "MSYS Makefiles" -DCMAKE_MAKE_PROGRAM="$(to_mixed "$DEVKITPRO_POSIX/msys2/usr/bin/make.exe")")
    fi
    "$CMAKE_BIN" \
        -S "$(to_mixed "$DEPS/src/sdl2")" \
        -B "$(to_mixed "$build")" \
        "${gen[@]+"${gen[@]}"}" \
        -DCMAKE_TOOLCHAIN_FILE="$(to_mixed "$ROOT/tools/cmake/WiiU.cmake")" \
        -DCMAKE_INSTALL_PREFIX="$(to_mixed "$PREFIX")" \
        -DCMAKE_BUILD_TYPE=Release
    "$CMAKE_BIN" --build "$(to_mixed "$build")" -j"$JOBS" -- ${make_env[@]+"${make_env[@]}"}
    "$CMAKE_BIN" --install "$(to_mixed "$build")"
    rm -f "$PREFIX"/.sdl2-*
    touch "$stamp"
}

for lib in $ONLY; do
    declare -F "build_$lib" >/dev/null || { echo "Unknown library: $lib (ffmpeg, sdl2)" >&2; exit 1; }
done
for lib in $ONLY; do "build_$lib"; done
echo "Dependencies installed to $PREFIX"
