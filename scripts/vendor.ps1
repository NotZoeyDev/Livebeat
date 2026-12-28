# The Windows side of vendor.sh: builds the pinned GLSL -> SPIR-V -> HLSL translator and Spout2 into
# native/vendor/{include,lib}. Run once after cloning, or after changing a revision here or in vendor.sh.
# Needs CMake, LLVM and the Visual Studio Build Tools with the C++ workload.
$ErrorActionPreference = 'Stop'
$SpoutRev = 'f49e2f469f8cb25f559a6eaa61a3f5b8173fc100' # 2.007.017

$root = Split-Path $PSScriptRoot -Parent
$out = "$root/native/vendor"
$work = Join-Path ([IO.Path]::GetTempPath()) "livebeat-vendor-$PID"

function Run($program) {
    # Tools write progress to stderr, which is no error.
    $ErrorActionPreference = 'Continue'
    $said = & $program @args 2>&1
    if ($LASTEXITCODE -ne 0) { throw "$program $args`n$($said -join "`n")" }
}
function Revision($name) {
    # Both systems translate shaders with the same code, so the revisions are written once.
    $line = Select-String -Path "$PSScriptRoot/vendor.sh" -Pattern "^$name=(\w+)$"
    if (!$line) { throw "vendor.sh does not say $name" }
    $line.Matches[0].Groups[1].Value
}
function Fetch($url, $rev, $dir) {
    Run git init -q "$work/$dir"
    Run git -C "$work/$dir" fetch -q --depth 1 $url $rev
    Run git -C "$work/$dir" checkout -q FETCH_HEAD
}
function Build($dir) {
    Run cmake -S "$work/$dir" -B "$work/$dir/b" -A x64 '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL' '-DCMAKE_POLICY_DEFAULT_CMP0091=NEW' @args
    Run cmake --build "$work/$dir/b" --config Release --parallel
}
function Tool($name) {
    $found = Get-Command $name -ErrorAction SilentlyContinue
    if ($found) { return $found.Source }
    $usual = "$env:ProgramFiles\LLVM\bin\$name.exe"
    if (Test-Path $usual) { return $usual }
    throw "$name is missing; install LLVM: winget install LLVM.LLVM"
}

New-Item -ItemType Directory -Force $work | Out-Null
try {
    Fetch https://github.com/KhronosGroup/glslang (Revision GLSLANG_REV) glslang
    Fetch https://github.com/KhronosGroup/SPIRV-Cross (Revision SPIRV_CROSS_REV) spirv-cross
    Fetch https://github.com/leadedge/Spout2 $SpoutRev spout
    Build glslang -DENABLE_OPT=OFF -DENABLE_HLSL=OFF -DENABLE_GLSLANG_BINARIES=OFF -DGLSLANG_TESTS=OFF
    # The HLSL writer is built on the GLSL one.
    Build spirv-cross -DSPIRV_CROSS_CLI=OFF -DSPIRV_CROSS_ENABLE_TESTS=OFF -DSPIRV_CROSS_ENABLE_MSL=OFF `
        -DSPIRV_CROSS_ENABLE_CPP=OFF -DSPIRV_CROSS_ENABLE_REFLECT=OFF -DSPIRV_CROSS_ENABLE_UTIL=OFF

    $sdk = "$work/spout/SPOUTSDK"
    $sources = @("$root/native/win/spout.cpp", "$sdk/SpoutDirectX/SpoutDX/SpoutDX.cpp") +
        ('Copy', 'DirectX', 'FrameCount', 'SenderNames', 'SharedMemory', 'Utils' | ForEach-Object { "$sdk/SpoutGL/Spout$_.cpp" })
    New-Item -ItemType Directory -Force "$work/spout/b" | Out-Null
    Run (Tool clang-cl) /nologo /c /MD /O2 /EHsc /std:c++17 /w -mssse3 /DSPOUT_BUILD_STATIC /DNDEBUG "/Fo$work/spout/b/" `
        "/I$sdk/SpoutGL" "/I$sdk/SpoutDirectX/SpoutDX" "/I$root/native/win" @sources

    Remove-Item -Recurse -Force "$out/include", "$out/lib" -ErrorAction SilentlyContinue
    foreach ($dir in 'include/glslang/Include', 'include/glslang/Public', 'include/spirv_cross', 'include/spout', 'lib') {
        New-Item -ItemType Directory -Force "$out/$dir" | Out-Null
    }
    Run (Tool llvm-lib) /nologo "/out:$out/lib/spout.lib" @((Get-ChildItem "$work/spout/b/*.obj").FullName)
    Copy-Item "$work/glslang/glslang/Include/glslang_c_*.h", "$work/glslang/glslang/Include/visibility.h" "$out/include/glslang/Include/"
    Copy-Item "$work/glslang/glslang/Public/resource_limits_c.h" "$out/include/glslang/Public/"
    Copy-Item "$work/spirv-cross/spirv_cross_c.h", "$work/spirv-cross/spirv.h", "$work/spirv-cross/LICENSE" "$out/include/spirv_cross/"
    Copy-Item "$work/glslang/LICENSE.txt" "$out/include/glslang/"
    Copy-Item "$work/spout/LICENSE" "$out/include/spout/"
    Copy-Item "$work/glslang/b/glslang/Release/*.lib", "$work/spirv-cross/b/Release/*.lib" "$out/lib/"
    Write-Output "vendored into $out"
} finally {
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
