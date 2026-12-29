# The Vulkan renderer's shaders, translated beforehand on the PC: port\build\vkpack\shaders.spv, which apk.ps1 puts into the app.
# Every program of shaderlist.txt and of pipelines.txt; only what is new is translated.
#   ./vkpack.ps1 [-From DIR,...]   -From: first the pipelines of these folders' pipelines.txt are added to port\tools\pipelines.txt
param([string[]]$From = @(), [switch]$Again)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path; $b = "$root\port\build"; New-Item -ItemType Directory -Force "$b\vkpack" | Out-Null
$list = "$root\port\tools\pipelines.txt"; $head = "# The Last Story's pipelines (wiikit, vkgl.cpp): the registers that shape a program | how it was drawn. In the order they were first seen."
$have = [Collections.Generic.List[string]]::new(); $seen = [Collections.Generic.HashSet[string]]::new()
foreach ($f in @($list) + @($From | ForEach-Object { "$_\pipelines.txt" })) { if (Test-Path $f) { foreach ($l in [IO.File]::ReadAllLines($f)) { if ($l -and $l[0] -ne '#' -and $l.Contains('|') -and $seen.Add($l)) { $have.Add($l) } } } }
[IO.File]::WriteAllText($list, $head + "`n" + ($have -join "`n") + "`n")
if ($Again) { Remove-Item "$b\vkpack\shaders.spv" -ErrorAction SilentlyContinue }
$env:SDL_WINDOW_ACTIVATE_WHEN_SHOWN = '0'; $env:WIIKIT_VKPACK = "$b\vkpack\shaders.spv"; $env:WIIKIT_PIPELINES = $list
try { $env:PATH = "$root\tools-local\msys64\clang64\bin;$env:PATH"; & "$b\recomp-build\wiiboot.exe" "$b\extract" --shader-list "$root\port\tools\shaderlist.txt" --no-audio 2>&1 | Where-Object { "$_" -match '^vulkan' } } finally { Remove-Item env:WIIKIT_VKPACK, env:WIIKIT_PIPELINES }
"$($have.Count) pipelines; shaders.spv $([math]::Round((Get-Item "$b\vkpack\shaders.spv").Length / 1MB, 1)) MB"