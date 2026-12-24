#!/bin/bash
# tools/linux/translator.sh: build/linux/translator, the shader translator (tools/maxwell/spirv_harness) as a program of
# its own for Linux x86-64, .NET included, for the AppImage. Ryujinx's translator (MIT) comes from the commit below, named
# by its hash; the .NET packages from NuGet. Needs git, python3 and the .NET 10 SDK.
set -euo pipefail
cd "$(dirname "$0")/../.."
RYUBING_URL=${RYUBING_URL:-https://codeberg.org/Software_arch/Ryubing.git}
RYUBING=a82350bb77
SRC=private/third_party/ryubing OUT=build/linux/translator
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1

if [ ! -f $SRC/src/Ryujinx.Graphics.Shader/Ryujinx.Graphics.Shader.csproj ]; then
    rm -rf $SRC && mkdir -p "$(dirname $SRC)"
    git clone -q --filter=blob:none --no-checkout "$RYUBING_URL" $SRC
    git -C $SRC checkout -q $RYUBING
fi
rm -rf $OUT
dotnet publish tools/maxwell/spirv_harness/SpirvHarness.csproj -c Release -r linux-x64 --self-contained \
    -p:DebugType=none -p:DebugSymbols=false -o $OUT
cp $SRC/LICENSE.txt $OUT/LICENSE-Ryujinx.txt
test -x $OUT/spirv_harness && du -sh $OUT
