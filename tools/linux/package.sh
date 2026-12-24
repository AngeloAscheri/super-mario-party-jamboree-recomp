#!/bin/bash
# tools/linux/package.sh (inside the build container: tools/linux/appimage.sh): the AppImage. After Savage Wind's and
# SuperWonders' tools/linux/package.sh (MIT).
#
# No game code inside: the player's PC builds it from their own files (tools/setup_game.py). So the image carries what
# that needs, in usr/bin/game-build/: the recompiler and the tools, the shader translator, a Python, and clang 21 with a
# sysroot of this container's glibc and libstdc++ (at run time the game's code uses the system's, as the program does).
set -euo pipefail
cd "$(dirname "$0")/../.."
L=$PWD/build/linux B=$PWD/build/linux/program T=$PWD/build/linux/toolchain PYDIR=$PWD/build/linux/python
APPDIR=$L/AppDir OUTDIR=$PWD/build/dist SRC=$L/src
VERSION=$(tr -d '\r\n' < VERSION)
OUT=$OUTDIR/smp-recomp-$VERSION-x86_64.AppImage
export JOBS=${JOBS:-$(nproc)}
GCCV=$(ls /usr/lib/gcc/x86_64-linux-gnu | sort -n | tail -1)

fetch() {  # url sha256 file: downloads pinned by their SHA-256
    mkdir -p "$SRC"
    [ -f "$SRC/$3" ] || { curl -fsSL --proto '=https' -o "$SRC/$3.part" "$1" && mv "$SRC/$3.part" "$SRC/$3"; }
    echo "$2  $SRC/$3" | sha256sum -c --quiet
}

echo "== FFmpeg"
export NX_THIRD_PARTY=$L/third_party
[ -f "$NX_THIRD_PARTY/ffmpeg/LICENSE.md" ] || tools/build_ffmpeg.sh > "$L/ffmpeg.log" 2>&1 || { tail -30 "$L/ffmpeg.log"; exit 1; }

echo "== the program (no game code: NX_GAME_LIBRARY; SDL3 linked in: Ubuntu 22.04 has none)"
cmake -S . -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNX_GAME=jamboree -DNX_GAME_LIBRARY=ON -DNX_SDL_BUNDLED=ON \
      -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld \
      -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld -DNX_GEN_DIR="$L/no-gen" -DNX_FFMPEG_DIR="$NX_THIRD_PARTY/ffmpeg" > "$L/cmake.log" 2>&1 \
      || { tail -30 "$L/cmake.log"; exit 1; }
if grep -q 'FFmpeg not found' "$L/cmake.log"; then echo "the program would have no movies: FFmpeg not found"; exit 1; fi
ninja -C "$B" -j"$JOBS" jamboree > "$L/ninja.log" 2>&1 || { tail -40 "$L/ninja.log"; exit 1; }
for so in "$B"/jamboree_runtime_v[23].so; do patchelf --set-rpath '$ORIGIN/lib' "$so"; done

echo "== the compiler: clang 21 and lld, with the libraries they need that a base system may not have"
rm -rf "$T" && mkdir -p "$T/bin" "$T/lib/clang"
cp -L /usr/lib/llvm-21/bin/clang-21 "$T/bin/clang"
printf '#!/bin/sh\nexec "$(dirname "$0")/clang" --driver-mode=g++ "$@"\n' > "$T/bin/clang++"  # (C++, without a second copy)
chmod +x "$T/bin/clang++"
cp -L /usr/lib/llvm-21/bin/lld "$T/bin/ld.lld"
cp -RL /usr/lib/llvm-21/lib/clang/21 "$T/lib/clang/"  # (its own headers: <bin>/../lib/clang/21)
needed() { readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
BASE='^(libc|libm|libdl|libpthread|librt|libstdc\+\+|libgcc_s)\.so|^ld-linux'
todo=("$T/bin/clang" "$T/bin/ld.lld")
while [ ${#todo[@]} -gt 0 ]; do
    f=${todo[0]}; todo=("${todo[@]:1}")
    for n in $(needed "$f"); do
        if [[ $n =~ $BASE ]] || [ -e "$T/lib/$n" ]; then continue; fi
        src=$(ldconfig -p | sed -n "s/^\s*$n (libc6,x86-64) => //p" | head -1)
        [ -n "$src" ] || src=$(find /usr/lib/llvm-21/lib -name "$n" | head -1)
        [ -n "$src" ] || { echo "toolchain: $(basename "$f") needs $n, not found"; exit 1; }
        cp -L "$src" "$T/lib/$n" && patchelf --set-rpath '$ORIGIN' "$T/lib/$n"
        todo+=("$T/lib/$n")
    done
done
patchelf --set-rpath '$ORIGIN/../lib' "$T/bin/clang" "$T/bin/ld.lld"
# The sysroot: glibc's and libstdc++'s headers, and what linking a shared library against them needs. Only for building.
S=$T/sysroot
for pkg in libc6-dev linux-libc-dev "libstdc++-$GCCV-dev" "libgcc-$GCCV-dev" libc6 libstdc++6 libgcc-s1; do
    dpkg -L "$pkg" | while read -r f; do
        [ -f "$f" ] || [ -L "$f" ] || continue
        case $f in /usr/share/*|/etc/*|/usr/lib/x86_64-linux-gnu/gconv/*|/sbin/*|/usr/bin/*|/usr/sbin/*|/usr/include/linux/netfilter*) continue ;; esac
        mkdir -p "$S$(dirname "$f")" && cp -L "$f" "$S$f" 2>/dev/null || true
    done
done

echo "== Python: a relocatable CPython (python-build-standalone) with the setup's modules"
fetch https://github.com/astral-sh/python-build-standalone/releases/download/20261026/cpython-3.12.16+20261026-x86_64-unknown-linux-gnu-install_only.tar.gz \
      6a79e922e50006b601f29e688407659da1c2b86ebcd4e9c7254cf234be8b89de python-3.12.16.tar.gz
rm -rf "$PYDIR" && mkdir -p "$PYDIR" && tar -xzf "$SRC/python-3.12.16.tar.gz" -C "$PYDIR" --strip-components=1
PYTHONDONTWRITEBYTECODE=1 "$PYDIR/bin/python3" -m pip install -q --no-warn-script-location --no-compile \
    --disable-pip-version-check --root-user-action=ignore capstone==5.0.9 lz4==4.4.5 zstandard==0.25.0 fonttools==4.68.0
rm -rf "$PYDIR"/lib/python3.12/{test,idlelib,tkinter,ensurepip} "$PYDIR"/lib/python3.12/site-packages/pip* "$PYDIR/share"
# (the program has Python linked in, so the shared libpython beside it, 119 MB, goes; `strip` breaks the program, which
# LLVM's BOLT rewrote; the scripts in bin/ name this container's folders)
if ! readelf -d "$PYDIR/bin/python3.12" | grep -q libpython; then rm -f "$PYDIR"/lib/libpython3*.so*; fi
find "$PYDIR/lib/python3.12/site-packages" -name '*.so' -exec strip --strip-debug {} +
find "$PYDIR/bin" -mindepth 1 ! -name python3 ! -name python3.12 -delete
find "$PYDIR" -name __pycache__ -prune -exec rm -rf {} +

echo "== the package"
python3.12 tools/pack_release.py pack --build "$B" --out "$APPDIR" --toolchain "$T" --python "$PYDIR" \
    --translator "$L/translator" --ffmpeg "$NX_THIRD_PARTY/ffmpeg" --font /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf
LIC=$APPDIR/usr/share/licenses/smp-recomp
for pkg in clang-21 libllvm21 lld-21 libc6-dev "libstdc++-$GCCV-dev" linux-libc-dev fonts-dejavu-core; do
    cp -L "/usr/share/doc/$pkg/copyright" "$LIC/$pkg"
done
for lib in "$T"/lib/*.so*; do  # (what clang needs besides LLVM: zlib, zstd, libxml2, ICU...)
    pkg=$(dpkg -S "*/$(basename "$lib")" 2>/dev/null | head -1 | cut -d: -f1)
    [ -z "$pkg" ] || [ ! -f "/usr/share/doc/$pkg/copyright" ] || cp -L "/usr/share/doc/$pkg/copyright" "$LIC/$pkg"
done
find "$B/_deps" -maxdepth 2 -path '*sdl3-src/LICENSE.txt' -exec cp {} "$LIC/SDL3" \;
cp tools/linux/AppRun "$APPDIR/" && chmod +x "$APPDIR/AppRun"
cp tools/linux/{smp-recomp.desktop,smp-recomp.svg,recomplauncher.json} "$APPDIR/" && ln -sf smp-recomp.svg "$APPDIR/.DirIcon"
python3.12 tools/pack_release.py check "$APPDIR"

fetch https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
      ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0 appimagetool-x86_64.AppImage
fetch https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
      2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d runtime-x86_64
chmod +x "$SRC/appimagetool-x86_64.AppImage"
mkdir -p "$OUTDIR"
APPIMAGE_EXTRACT_AND_RUN=1 ARCH=x86_64 "$SRC/appimagetool-x86_64.AppImage" --no-appstream \
    --runtime-file "$SRC/runtime-x86_64" "$APPDIR" "$OUT.part" > "$L/appimagetool.log" 2>&1 || { tail -20 "$L/appimagetool.log"; exit 1; }
mv "$OUT.part" "$OUT"
(cd "$OUTDIR" && sha256sum "$(basename "$OUT")" && ls -la "$(basename "$OUT")")
