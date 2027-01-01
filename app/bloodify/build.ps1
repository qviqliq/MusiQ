# Builds out\MusiQ: the program, its fonts, the made-up covers and the compiled visuals. Wants Blood 0.0.26 on the PATH and
# BLOOD_CC pointing at clang, as the README of Blood says.
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
Push-Location $root
try {
    $to = "$root\out\MusiQ"
    New-Item -ItemType Directory -Force "$to\fonts", "$to\covers", "$to\shaders" | Out-Null
    blood build bloodify.main -o "$to\MusiQ.exe"
    if ($LASTEXITCODE) { throw 'MusiQ was not built' }
    # Blood links console programs. This one has a window, so it is marked as such: no black window beside it.
    $exe = [IO.File]::ReadAllBytes("$to\MusiQ.exe")
    $at = [BitConverter]::ToInt32($exe, 0x3c) + 0x5c
    if ($exe[$at] -ne 3 -and $exe[$at] -ne 2) { throw 'not the header that was expected' }
    $exe[$at] = 2
    [IO.File]::WriteAllBytes("$to\MusiQ.exe", $exe)
    Copy-Item app\bloodify\fonts\*.ttf, app\bloodify\fonts\*.txt "$to\fonts"
    Copy-Item app\bloodify\pretend\covers\*.jpg "$to\covers"
    # The licences ask to go along with every copy.
    New-Item -ItemType Directory -Force "$to\licenses" | Out-Null
    Copy-Item LICENSE, NOTICE $to
    Copy-Item licenses\* "$to\licenses" -Recurse -Force
    foreach ($of in 'librespot', 'vorbis', 'app\bloodify') { Copy-Item "$of\NOTICE" "$to\licenses\NOTICE-$(Split-Path $of -Leaf).txt" }
    # The compiler for the visuals takes seconds, so theirs are made here. The tool keeps them where LOCALAPPDATA points.
    blood build visuals.vis.main -o "$root\out\vis.exe"
    if ($LASTEXITCODE) { throw 'vis was not built' }
    $keep = "$root\out\made"
    New-Item -ItemType Directory -Force $keep | Out-Null
    $was = $env:LOCALAPPDATA
    $env:LOCALAPPDATA = $keep
    try {
        $jobs = foreach ($look in 'tunnel', 'light-show', 'melt', 'minimal', 'blocks', 'mercury', 'night-city', 'echo') { Start-Process "$root\out\vis.exe" "shot $look --at 1 --size 320x180 -o `"$keep\$look.png`"" -NoNewWindow -PassThru }
        $jobs | Wait-Process
    } finally { $env:LOCALAPPDATA = $was }
    Copy-Item "$keep\MusiQ\cache\shaders\*.cso" "$to\shaders"
    "$((Get-ChildItem "$to\shaders").Count) visuals compiled; $to"
} finally { Pop-Location }
