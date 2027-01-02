param(
    [Parameter(Mandatory)][string]$SvtSource,
    [Parameter(Mandatory)][string]$WorkDir,
    [string]$SunshineBuild = (Join-Path $PSScriptRoot '../../../build-tests')
)

$ErrorActionPreference = 'Stop'
$svt = (Resolve-Path -LiteralPath $SvtSource).Path
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
$pyro = (Resolve-Path -LiteralPath (Join-Path $SunshineBuild 'pyrowave')).Path
$out = [System.IO.Directory]::CreateDirectory($WorkDir).FullName
$archives = @(
    'libpyrowave-c-api-static.a', 'libpyrowave.a',
    'Granite/vulkan/libgranite-vulkan.a', 'Granite/third_party/libgranite-volk.a',
    'Granite/util/libgranite-util.a', 'Granite/math/libgranite-math.a'
) | ForEach-Object { (Resolve-Path -LiteralPath (Join-Path $pyro $_)).Path }

cmake -S $svt -B "$out/xsbuild" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_APPS=OFF `
    -DBUILD_SHARED_LIBS=OFF -DJPEGXS_LTO=OFF "-DCMAKE_OUTPUT_DIRECTORY=$out/lib"
if ($LASTEXITCODE) { throw 'SVT-JPEG-XS configuration failed' }
cmake --build "$out/xsbuild" -j 6
if ($LASTEXITCODE) { throw 'SVT-JPEG-XS build failed' }

$includes = @("-I$root/third-party/pyrowave", "-I$svt/Source/API",
    "-I$root/third-party/pyrowave/third_party/Granite/third_party/khronos/vulkan-headers/include")
g++ -O2 -DNDEBUG -std=c++20 -Wall -Wextra @includes "$PSScriptRoot/probe.cpp" `
    "$out/lib/libSvtJpegxs.a" @archives -lpthread -lole32 -luuid -lgdi32 -luser32 -lwinmm `
    -lws2_32 -ld3d11 -ldxgi -o "$out/probe.exe"
if ($LASTEXITCODE) { throw 'probe build failed' }
