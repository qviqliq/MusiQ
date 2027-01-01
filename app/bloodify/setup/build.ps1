# Packs out\MusiQ, which app\bloodify\build.ps1 made, into out\release\MusiQ-Setup-<version>.exe. Wants clang and llvm-rc on the
# PATH; makecab comes with Windows.
param([string]$Version = '')
$ErrorActionPreference = 'Stop'
if (-not $Version) { $Version = [regex]::Match([IO.File]::ReadAllText("$PSScriptRoot\..\update.blood"), 'VERSION: str = "([0-9.]+)"').Groups[1].Value }
if (-not $Version) { throw 'update.blood names no version' }
$root = (Resolve-Path "$PSScriptRoot\..\..\..").Path
$from = "$root\out\MusiQ"
$made = "$root\out\setup"
$to = "$root\out\release"
if (-not (Test-Path "$from\MusiQ.exe")) { throw 'out\MusiQ is not there: run app\bloodify\build.ps1 first' }
if (@(Get-ChildItem "$from\shaders\*.cso").Count -ne 8) { throw 'the compiled visuals are not there' }
New-Item -ItemType Directory -Force $made, $to | Out-Null
Push-Location $PSScriptRoot
try {
    $numbers = ($Version -replace '\.', ',') + ',0'
    $c = '-std=c17', '-O2', '-Wall', '-Wextra', '-DUNICODE', '-D_UNICODE', '-D_CRT_SECURE_NO_WARNINGS', "-DVERSION=`\`"$Version`\`"", '-fms-runtime-lib=static'
    # Loads Windows' own libraries only, never one that lies beside it among the downloads.
    $link = '-Wl,/SUBSYSTEM:WINDOWS', '-Wl,/DEPENDENTLOADFLAG:0x800', '-Wl,/MANIFEST:NO'
    foreach ($l in 'user32', 'gdi32', 'shell32', 'ole32', 'advapi32', 'comctl32', 'dwmapi', 'setupapi', 'shlwapi', 'uuid') { $link += "-l$l" }
    function Build($out, [string[]]$more, [string[]]$rcMore) {
        $res = "$made\$out.res"
        & llvm-rc /nologo /C 65001 /D "VERSION=\`"$Version\`"" /D "NUMBERS=$numbers" @rcMore /FO $res setup.rc
        if ($LASTEXITCODE) { throw "the resources of $out" }
        & clang @c @more setup.c $res -o "$made\$out.exe" @link
        if ($LASTEXITCODE) { throw "$out was not built" }
    }
    Build 'uninstall' @('-DREMOVER') @('/D', 'REMOVER')
    # Everything of the program, by name in the cabinet as it will lie on the disk.
    $ddf = '.OPTION EXPLICIT', '.Set Cabinet=on', '.Set Compress=on', '.Set CompressionType=LZX', '.Set CompressionMemory=21',
        '.Set MaxDiskSize=0', '.Set UniqueFiles=off', '.Set RptFileName=nul', '.Set InfFileName=nul',
        ".Set DiskDirectoryTemplate=`"$made`"", '.Set CabinetNameTemplate=musiq.cab'
    foreach ($f in Get-ChildItem $from -Recurse -File) { $ddf += "`"$($f.FullName)`" `"$($f.FullName.Substring($from.Length + 1))`"" }
    $ddf += "`"$made\uninstall.exe`" `"uninstall.exe`""
    [IO.File]::WriteAllLines("$made\musiq.ddf", $ddf)
    & makecab /V1 /F "$made\musiq.ddf" | Out-Null
    if ($LASTEXITCODE) { throw 'the cabinet was not made' }
    $cab = "$made\musiq.cab" -replace '\\', '/'
    Build 'setup' @() @('/D', "CABINET=\`"$cab\`"")
    $name = "MusiQ-Setup-$Version.exe"
    Copy-Item "$made\setup.exe" "$to\$name" -Force
    $sum = (Get-FileHash "$to\$name" -Algorithm SHA256).Hash.ToLower()
    [IO.File]::WriteAllText("$to\$name.sha256", "$sum  $name`n")
    "$to\$name, $([math]::Round((Get-Item "$to\$name").Length / 1MB, 1)) MB"
} finally { Pop-Location }
