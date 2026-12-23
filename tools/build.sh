#!/bin/bash
# Configure and build. Usage: tools/build.sh [target ...] (default: the program and the game code library).
# On an immutable distribution run it inside the development container: distrobox enter <box> -- tools/build.sh
set -e
cd "$(dirname "$0")/.."
B=private/jamboree/build
[ -f $B/build.ninja ] || cmake -S . -B $B -G Ninja -DNX_GAME=jamboree -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld \
    -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld
nice ninja -C $B -k 0 -j "${JOBS:-16}" "${@:-all}"
