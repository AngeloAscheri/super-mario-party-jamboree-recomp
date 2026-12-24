#!/bin/bash
# tools/linux/appimage.sh: build/dist/smp-recomp-<version>-x86_64.AppImage, packed by tools/linux/package.sh in an Ubuntu
# 22.04 container (podman; tools/linux/Containerfile), so that it runs on distributions with glibc 2.35 or later. Run
# tools/linux/translator.sh first. After Savage Wind's and SuperWonders' tools/linux/appimage.sh (MIT).
set -euo pipefail
cd "$(dirname "$0")/../.."
[ -x build/linux/translator/spirv_harness ] || { echo "run tools/linux/translator.sh first"; exit 1; }
IMAGE=localhost/smp-recomp-build:amd64
podman build -q -t $IMAGE -f tools/linux/Containerfile tools/linux >/dev/null
# (label=disable: SELinux would hide the checkout from the container; relabelling it would touch every file)
podman run --rm --security-opt label=disable -v "$PWD:/src" -w /src -e PACK_HOME="$HOME" -e JOBS="${JOBS:-}" \
    $IMAGE tools/linux/package.sh
