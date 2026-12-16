#!/bin/bash
# Release build shared by the regular CI jobs and both sides of the
# engine comparison. Run from the mounted source root in the build image.
set -euo pipefail
work=/work
gen="$work/gen/recomp/gen"
mkdir -p "$gen"
cp templates/runtime/recomp_types.h "$gen/"
link=(python3 .github/ci/link_check.py --log "$work/build.log" "$gen")

case "$1" in
windows)
    "${link[@]}" launcher/windows/build.sh "$work" ci \
        -DJSRF_GEN_DIR="$gen" -DCMAKE_EXE_LINKER_FLAGS=-Wl,--error-limit=0
    exit 0
    ;;
gcc | clang) ;;
*) echo "Unknown engine build: $1" >&2; exit 2 ;;
esac

python3 .github/ci/fetch.py \
    https://github.com/libsdl-org/SDL/releases/download/release-2.30.12/SDL2-2.30.12.tar.gz \
    "$work/SDL2-2.30.12.tar.gz" "$(sed -n 's/^sha256=//p' launcher/linux/sdl.sh)"
if [[ "$1" == gcc ]]; then
    launcher/linux/sdl.sh "$work/SDL2-2.30.12.tar.gz" "$work/sdl"
    CC=gcc CXX=g++ cmake -S port -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DNV2A_GL_CONTEXT=sdl -DOpenGL_GL_PREFERENCE=LEGACY -DCMAKE_PREFIX_PATH="$work/sdl" \
        -DJSRF_GEN_DIR="$gen" -DJSRF_VERSION=ci > "$work/cmake.log" \
        || { cat "$work/cmake.log"; exit 1; }
    "${link[@]}" cmake --build "$work/build"
else
    "${link[@]}" launcher/linux/build.sh "$work" -DJSRF_GEN_DIR="$gen" -DJSRF_VERSION=ci
fi
