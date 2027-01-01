# Builds Livebeat for other PCs: an installer for one user, which goes into AppData, and a zip to unpack anywhere.
# Both come out in target/dist and hold the same files. Projects and settings are kept beside the program.
#   powershell -ExecutionPolicy Bypass -File scripts/package.ps1
# Needs what building needs (see docs/building.md). NSIS, which makes the installer, is fetched once into target/tools.
$ErrorActionPreference = 'Stop'
# PowerShell runs on a Mac too.
if ($IsMacOS) { & "$PSScriptRoot/package.sh"; exit $LASTEXITCODE }
$NsisVersion = '3.11'
$NsisHash = 'c7d27f780ddb6cffb4730138cd1591e841f4b7edb155856901cdf5f214394fa1'

$root = Split-Path $PSScriptRoot -Parent
$dist = "$root/target/dist"
$app = "$root/target/package/Livebeat"
$tools = "$root/target/tools"

function Run($program) {
    # Tools write progress to stderr, which is no error.
    $ErrorActionPreference = 'Continue'
    $said = & $program @args 2>&1
    if ($LASTEXITCODE -ne 0) { throw "$program $args`n$($said -join "`n")" }
    $said
}
function Place($from, $to) {
    New-Item -ItemType Directory -Force (Split-Path "$app/$to") | Out-Null
    Copy-Item -LiteralPath $from "$app/$to"
}
function Write-Text($path, $lines) { [IO.File]::WriteAllText($path, ($lines -join "`n") + "`n", (New-Object Text.UTF8Encoding $false)) }

function Find-Blood {
    if ($env:BLOOD) { return $env:BLOOD }
    $usual = "$env:LOCALAPPDATA/Programs/Blood/bin/blood.exe"
    if (Test-Path $usual) { return $usual }
    $found = Get-Command blood -ErrorAction SilentlyContinue
    if ($found) { return $found.Source }
    throw 'Blood is missing; see docs/building.md'
}
# The C++ libraries of Visual Studio that Windows does not have by itself, which programs may bring along.
function Find-Runtime {
    $where = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
    if (Test-Path $where) {
        foreach ($place in Run $where -products '*' -sort -property installationPath) {
            $found = Get-ChildItem "$place/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT" -Directory -ErrorAction SilentlyContinue |
                Sort-Object { [version]$_.Parent.Parent.Name } | Select-Object -Last 1
            if ($found) { return $found.FullName }
        }
    }
    throw 'The Visual Studio Build Tools with the C++ workload are missing'
}
function Find-Nsis {
    $folder = "$tools/nsis-$NsisVersion"
    if (!(Test-Path "$folder/makensis.exe")) {
        New-Item -ItemType Directory -Force $tools | Out-Null
        $zip = "$tools/nsis.zip"
        Run "$env:SystemRoot/System32/curl.exe" -fsSL --retry 3 -o $zip "https://downloads.sourceforge.net/project/nsis/NSIS%203/$NsisVersion/nsis-$NsisVersion.zip" | Out-Null
        if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $NsisHash) { throw "NSIS did not arrive as expected; delete $zip and try again" }
        Expand-Archive $zip $tools -Force
        Remove-Item $zip
    }
    "$folder/makensis.exe"
}

if (!(Test-Path "$root/native/vendor/lib/spout.lib")) { throw 'Run scripts/vendor.ps1 first' }
$line = Select-String -Path "$root/package.blood" -Pattern '^\s*version: "(\d+\.\d+\.\d+)"' | Select-Object -First 1
if (!$line) { throw 'package.blood does not say a version like 1.2.3' }
$version = $line.Matches[0].Groups[1].Value
$blood = Find-Blood
$env:BLOOD = $blood
if (Test-Path "$env:ProgramFiles/LLVM/bin") { $env:PATH += ";$env:ProgramFiles\LLVM\bin" }

Push-Location $root
try {
    Write-Host "Livebeat $version"
    Remove-Item -Recurse -Force "$root/target/package" -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force $app, $dist | Out-Null

    Write-Host '  the app'
    Run $blood build livebeat.main --release -o "$app/Livebeat.exe" | Out-Null
    $runtime = Find-Runtime
    foreach ($name in 'msvcp140', 'vcruntime140', 'vcruntime140_1') { Place "$runtime/$name.dll" "$name.dll" }

    # Only what is in Git: a node made for one show is nobody else's.
    foreach ($file in Run git -c core.quotepath=off ls-files examples nodes stage surfaces) { if ($file -notlike '*_tests.blood') { Place "$root/$file" $file } }
    Place "$root/AGENTS.md" 'AGENTS.md'
    # The picture every new Image node starts with.
    Place "$root/images/livebeat.png" 'images/livebeat.png'
    # Nodes can be written and built there as well, with Blood installed.
    Write-Text "$app/workspace.blood" ((Get-Content "$root/workspace.blood") -replace '"\.", ', '')
    $vendor = "$root/native/vendor/include"
    Place "$vendor/glslang/LICENSE.txt" 'licenses/glslang.txt'
    Place "$vendor/spirv_cross/LICENSE" 'licenses/SPIRV-Cross.txt'
    Place "$vendor/spout/LICENSE" 'licenses/Spout2.txt'
    Place "$root/native/win/DejaVuSansMono-LICENSE.txt" 'licenses/DejaVu Sans Mono.txt'
    Place "$root/native/model/LICENSES.txt" 'licenses/3D models.txt'
    Place "$root/native/ndi/LICENSE.txt" 'licenses/NDI headers.txt'
    $home_of_blood = Split-Path (Split-Path $blood)
    foreach ($name in 'LICENSE', 'THIRD-PARTY-NOTICES.md', 'UNICODE-LICENSE.txt') {
        if (Test-Path "$home_of_blood/$name") { Place "$home_of_blood/$name" "licenses/Blood $([IO.Path]::GetFileNameWithoutExtension($name)).txt" }
    }

    Write-Host '  its nodes'
    Run "$app/Livebeat.exe" ready-nodes | Out-Null
    foreach ($left in 'target', '.blood', 'package.lock') { Remove-Item -Recurse -Force "$app/$left" -ErrorAction SilentlyContinue }

    Write-Host '  the zip'
    $zip = "$dist/Livebeat-$version-portable.zip"
    Remove-Item $zip -ErrorAction SilentlyContinue
    # Windows' own tar; Compress-Archive of older systems writes names other programs cannot read.
    Run "$env:SystemRoot/System32/tar.exe" -a -c -f $zip -C "$root/target/package" Livebeat | Out-Null

    Write-Host '  the installer'
    $nsis = Find-Nsis
    $whole = (Get-Item $app).FullName
    $inside = { param($item) $item.FullName.Substring($whole.Length + 1) }
    $remove = @('!macro REMOVE_FILES')
    $remove += Get-ChildItem $app -Recurse -File | ForEach-Object { "Delete `"`$INSTDIR\$(& $inside $_)`"" }
    $remove += Get-ChildItem $app -Recurse -Directory | Sort-Object { $_.FullName.Length } -Descending | ForEach-Object { "RMDir `"`$INSTDIR\$(& $inside $_)`"" }
    $remove += '!macroend', '!macro REMOVE_OLD_NODES'
    $remove += Get-ChildItem "$app/nodes" -Directory | ForEach-Object { "Delete `"`$INSTDIR\nodes\$($_.Name)\ready-*.dll`"" }
    $remove += '!macroend'
    Write-Text "$root/target/package/remove.nsh" $remove
    $setup = "$dist/Livebeat-$version-setup.exe"
    # It only knows paths with \.
    $given = @("/DFILES=$whole", "/DREMOVE=$root/target/package/remove.nsh", "/DICON=$root/native/win/icon.ico", "/DOUT=$setup") | ForEach-Object { $_.Substring(0, 2) + $_.Substring(2).Replace('/', '\') }
    Run $nsis /V2 /WX "/DVERSION=$version" @given "$PSScriptRoot\installer.nsi" | Out-Null

    Remove-Item -Recurse -Force "$root/target/package"
    foreach ($made in $setup, $zip) { Write-Host ('{0}  {1:N1} MB' -f (Get-Item $made).FullName, ((Get-Item $made).Length / 1MB)) }
} finally { Pop-Location }
