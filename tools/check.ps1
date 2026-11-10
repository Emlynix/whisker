# Compiles the given sources with MSVC and runs their tests.
#
#   pwsh tools/check.ps1 src/keys.cpp src/theme.cpp       build + run tests
#   pwsh tools/check.ps1 -Syntax src/a.hpp src/b.cpp      compile only
#   pwsh tools/check.ps1 -Name mine -Filter theme src/keys.cpp   own build dir, test filter
#
# Each run uses build/check-<Name>, so parallel runs need different names.
[CmdletBinding(PositionalBinding = $false)]
param(
    [switch]$Syntax,
    [string]$Name = "default",
    [string]$Filter = "",
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Rest
)
$ErrorActionPreference = "Stop"
$root = (Split-Path $PSScriptRoot -Parent).Replace([char]92, [char]47)
$files = @($Rest)
$testArgs = @(if ($Filter) { $Filter })
if (-not $files) { "no files given"; exit 2 }

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
$dir = "$root/build/check-$Name"
Remove-Item -Recurse -Force $dir -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $dir | Out-Null

# One wrapper per file: unique object names (src/update.cpp vs
# src/view/update.cpp) and headers compile as their own unit.
if (-not $Syntax) { $files += "tests/test_main.cpp" }
$units = foreach ($f in $files) {
    if (-not (Test-Path "$root/$f")) { "missing $f"; exit 2 }
    $unit = "$dir/" + ($f -replace '[^A-Za-z0-9]', '_') + ".cpp"
    Set-Content $unit "#include `"$root/$f`"" -Encoding utf8NoBOM
    "`"$unit`""
}

# A response file keeps the quoting out of cmd.exe.
$libs = "user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib uuid.lib advapi32.lib d2d1.lib dwrite.lib dwmapi.lib " +
    "winhttp.lib bcrypt.lib hid.lib setupapi.lib cfgmgr32.lib bthprops.lib shlwapi.lib version.lib comctl32.lib"
$rsp = @(
    "/nologo /std:c++latest /EHs-c- /GR- /D_HAS_EXCEPTIONS=0 /W4 /utf-8 /MP /Od /MT /Zc:preprocessor"
    "/DWHISKER_TESTS /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS"
    '/DWHISKER_VERSION=\"0.9.0\"'
    "/I`"$root/src`" /I`"$root/build/gen`" /Fo`"$dir/`""
    $(if ($Syntax) { "/Zs" } else { "/Fe`"$dir/tests.exe`"" })
    $units
    $(if (-not $Syntax) { "/link /SUBSYSTEM:CONSOLE $libs" })
)
Set-Content "$dir/cl.rsp" $rsp -Encoding utf8NoBOM

cmd /c "`"$vcvars`" >nul 2>&1 && cl @`"$dir/cl.rsp`""
if ($LASTEXITCODE -ne 0) { "BUILD FAILED"; exit 1 }
if ($Syntax) { "syntax ok"; exit 0 }
& "$dir/tests.exe" @testArgs
exit $LASTEXITCODE
