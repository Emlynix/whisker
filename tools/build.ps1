# Configures and builds with MSVC + Ninja, then runs the unit tests.
#
#   pwsh tools/build.ps1                  Release -> build/msvc-release
#   pwsh tools/build.ps1 -Config Debug    Debug   -> build/msvc-debug
#   pwsh tools/build.ps1 -MinGW           g++ from PATH -> build/mingw-release
[CmdletBinding(PositionalBinding = $false)]
param(
    [ValidateSet("Release", "Debug")][string]$Config = "Release",
    [switch]$MinGW,
    [switch]$NoTests
)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$dir = "$root\build\$(if ($MinGW) { 'mingw' } else { 'msvc' })-$($Config.ToLower())"
# No manifest, like the Rust build; this also keeps mt.exe out of the link.
$flags = if ($MinGW) { "" } else { "-DCMAKE_EXE_LINKER_FLAGS_INIT=/MANIFEST:NO" }
$cmake = "cmake -S `"$root`" -B `"$dir`" -G Ninja -DCMAKE_BUILD_TYPE=$Config $flags && cmake --build `"$dir`""

if ($MinGW) {
    cmd /c $cmake
} else {
    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
    # CC/CXX: Ninja would otherwise pick the first compiler on PATH.
    cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1 && set CC=cl&& set CXX=cl&& $cmake"
}
if ($LASTEXITCODE -ne 0) { "BUILD FAILED"; exit 1 }
if (-not $NoTests) { & "$dir\whisker_tests.exe"; if ($LASTEXITCODE -ne 0) { exit 1 } }
Get-Item "$dir\whisker.exe" | ForEach-Object { "{0}  {1:N0} bytes" -f $_.FullName, $_.Length }
