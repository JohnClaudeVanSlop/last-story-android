# Builds the installable app, port\build\apk\laststory.apk, from libmain.so (port\build\android.ps1).
# The app holds the recompiled game code: never share it. The one that may be shared is made with -Kit: laststory-android-VERSION.apk, an app of its
# own ($Friends below), so it never takes the place of the played one or its saves.
#   -Beside FILE: another libmain.so goes in as libolder.so, to compare two versions (run.ps1 -Extra '--es lib older'). Not for playing.
# Every build carries the same Android version number (1000000): so each can be installed over each, an older one over a newer
# one too, without uninstalling. What tells them apart is the name: VERSION.txt, the commit and the time.
# Two apps come out, the same but for the name: laststory.apk to play, laststory-test.apk (org.laststory.port.test) for tests.
# The test app has an icon only if build\apk\test-icon.png is there (432 x 432, the middle 288 is seen): the user's own picture, for their devices only;
# it goes into no repository, not into laststory.apk, and with -Kit not into any app.
#   ./apk.ps1 -Keep           what was just built and tested is kept as "last good" (build\apk\good); duo.ps1 -LastGood installs it
#   -Commit C                  the wiikit commit -LibDir was built from, for the name, when another branch is checked out
#   -Kit DIR                    with the compiler (kit.py) and a libmain.so that holds nothing of the game (android.cmake, SPLIT): the device makes the game part
#   -AppDir DIR -OutDir DIR     an older version's Java, built into a folder of its own: only to compare
# The SDK is another project's: only read. The signing key is made once and kept in port\build\apk\key;
# an app signed with another key cannot be installed over this one, and uninstalling would delete the saves.
param([switch]$Keep, [string]$LibDir = 'android-pgo', [string]$Beside = '', [string]$AppDir = '', [string]$OutDir = '', [string]$Commit = '', [string]$Kit = '')
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..\..").Path
$Version = 1000000
if ($Keep) {
    $g = "$root\port\build\apk\good"; New-Item -ItemType Directory -Force $g | Out-Null
    $name = [IO.File]::ReadAllText("$root\port\build\apk\version.txt").Trim()
    $file = "$g\laststory-$($name -replace '[^0-9A-Za-z.]+', '-').apk"
    Copy-Item "$root\port\build\apk\laststory.apk" $file -Force
    if ((Get-FileHash $file).Hash -ne (Get-FileHash "$root\port\build\apk\laststory.apk").Hash) { throw 'the copy is not the same' }
    [IO.File]::WriteAllText("$g\last-good.txt", (Split-Path $file -Leaf) + "`n")
    return "kept as last good: $name"
}
$num = [IO.File]::ReadAllText("$PSScriptRoot\VERSION.txt").Trim()
$git = "$root\tools-local\msys64\usr\bin\git.exe"
$from = if ($Commit) { $Commit } else { (& $git -c "safe.directory=*" -C "$root\port\wiikit" rev-parse --short HEAD) + $(if (& $git -c "safe.directory=*" -C "$root\port\wiikit" status --porcelain -uno) { '+' }) }
$name = "$num ($from, $(Get-Date -Format 'd MMM HH:mm'))"
$b = "$root\port\build"; $app = if ($AppDir) { $AppDir } else { "$PSScriptRoot\app" }; $out = if ($OutDir) { $OutDir } else { "$b\apk" }; $w = "$out\work"; $keys = "$b\apk\key"
$sdk = "$env:LOCALAPPDATA\Android\Sdk"; $bt = "$sdk\build-tools\35.0.0"; $jar = "$sdk\platforms\android-35\android.jar"
$env:JAVA_HOME = "$env:USERPROFILE\.tools\jdk21"; $env:PATH = "$env:JAVA_HOME\bin;$env:PATH"
$sdl = "$root\tools-local\sdl3-android"
function Invoke-Tool([string]$what, [scriptblock]$do) { $said = & $do 2>&1; if ($LASTEXITCODE) { $said | Select-Object -First 40 | Out-Host; throw "$what failed" } }

if (Test-Path $w) { Remove-Item $w -Recurse -Force }
New-Item -ItemType Directory -Force "$w\classes", "$w\dex", "$w\assets", "$w\lib\arm64-v8a", $keys | Out-Null

# the files the game needs on the device, with their sizes: where they are here -> there (duo.ps1 copies by the same list)
$list = [Collections.Generic.List[string]]::new()
$x = "$b\extract"
Get-ChildItem $x -Recurse -File | Sort-Object FullName | ForEach-Object { $list.Add("$($_.Length)`tgame/" + $_.FullName.Substring($x.Length + 1).Replace('\', '/')) }
foreach ($p in @(Get-ChildItem "$b\fonts" -File | ForEach-Object { , @($_.FullName, "fonts/$($_.Name)") }) + , @("$b\recomp\symbols.tsv", 'symbols.tsv') + , @("$root\port\tools\shaderlist.txt", 'portlist.txt')) {
    $list.Add("$((Get-Item $p[0]).Length)`t$($p[1])")
}
[IO.File]::WriteAllText("$w\assets\files.txt", ($list -join "`n") + "`n")
Copy-Item "$w\assets\files.txt" "$out\files.txt" -Force

# shaders translated for Vulkan beforehand (vkpack.ps1) and the pipelines the game was seen to use
if ($Kit) { Remove-Item "$w\assets\files.txt"; Copy-Item "$b\fonts\font_japanese.bin", "$b\fonts\font_western.bin" "$w\assets";      # (no folder: aapt2 would write its name with a backslash)
    Copy-Item "$root\port\tools\shaderlist.txt" "$w\assets\portlist.txt"
    Invoke-Tool 'notices' { & "$root\tools-local\msys64\clang64\bin\python.exe" "$PSScriptRoot\phone\notices.py" "$b\phonekit\deb" "$root\tools-local\sdl3-android\share\licenses\SDL3\LICENSE.txt" "$w\assets\notices.txt" } }                 # it lists the game's files: the device makes its own from the disc copy
Copy-Item "$b\vkpack\shaders.spv", "$root\port\tools\pipelines.txt" "$w\assets"
Invoke-Tool 'aapt2 compile' { & "$bt\aapt2.exe" compile --dir "$app\res" -o "$w\res.zip" }
$Small = if (!$Kit -and !$AppDir) { "$b\phonekit\undub" }           # Python alone, for the undub patch (kitundub.py)
$mf = [IO.File]::ReadAllText("$app\AndroidManifest.xml"); if ($Kit -or $Small) { $mf = $mf.Replace('extractNativeLibs="false"', 'extractNativeLibs="true"') }      # programs can only be run from there
$Friends = 'io.github.johnclaudevanslop.laststory'; [IO.File]::WriteAllText("$w\AndroidManifest.xml", $mf); $as = if ($Kit) { @('--rename-manifest-package', $Friends, '--version-name', $num) } else { @('--version-name', $name) }
Invoke-Tool 'aapt2 link' { & "$bt\aapt2.exe" link -o "$w\base.apk" -I $jar --manifest "$w\AndroidManifest.xml" --version-code $Version @as -A "$w\assets" "$w\res.zip" }
$tm = $mf.Replace('android:label="@string/app_name"', 'android:label="Last Story TEST"'); $tr = @("$w\res.zip")
if (!$Kit -and (Test-Path "$b\apk\test-icon.png")) {
    New-Item -ItemType Directory -Force "$w\testres\drawable-nodpi", "$w\testres\mipmap-anydpi-v26", "$w\testres\values" | Out-Null
    Copy-Item "$b\apk\test-icon.png" "$w\testres\drawable-nodpi\test_icon_front.png"
    [IO.File]::WriteAllText("$w\testres\values\test.xml", '<?xml version="1.0" encoding="utf-8"?><resources><color name="test_icon_back">#FFFFFF</color></resources>')
    [IO.File]::WriteAllText("$w\testres\mipmap-anydpi-v26\test_icon.xml", '<?xml version="1.0" encoding="utf-8"?><adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android"><background android:drawable="@color/test_icon_back" /><foreground android:drawable="@drawable/test_icon_front" /></adaptive-icon>')
    Invoke-Tool 'aapt2 compile, the test icon' { & "$bt\aapt2.exe" compile --dir "$w\testres" -o "$w\testres.zip" }
    $tm = $tm.Replace('android:icon="@drawable/icon"', 'android:icon="@mipmap/test_icon"'); $tr += "$w\testres.zip"
} else { $tm = $tm.Replace('<category android:name="android.intent.category.LAUNCHER" />', '') }
[IO.File]::WriteAllText("$w\AndroidManifest.xml", $tm)
Invoke-Tool 'aapt2 link' { & "$bt\aapt2.exe" link -o "$w\test.apk" -I $jar --manifest "$w\AndroidManifest.xml" --rename-manifest-package org.laststory.port.test --version-code $Version --version-name $name -A "$w\assets" @tr }
$src = Get-ChildItem "$app\java" -Recurse -Filter *.java | ForEach-Object FullName
Invoke-Tool 'javac' { & javac.exe -nowarn -Xlint:-options --release 11 -classpath "$jar;$sdl\share\java\SDL3\SDL3-3.4.22.jar" -d "$w\classes" $src }
$classes = Get-ChildItem "$w\classes" -Recurse -Filter *.class | ForEach-Object FullName
Invoke-Tool 'd8' { & "$bt\d8.bat" --release --min-api 33 --lib $jar --output "$w\dex" $classes "$sdl\share\java\SDL3\SDL3-3.4.22.jar" }

# the libraries, without their debug names (the full one stays in build\android-arm64 for reading crash reports)
$strip = Get-ChildItem "$sdk\ndk\28.2.13676358\toolchains\llvm\prebuilt\*\bin\llvm-strip.exe" | Select-Object -First 1
$drv = @(if (Test-Path "$app\java\org\laststory\port\Driver.java") { 'libdriver.so', 'libhook_impl.so', 'libmain_hook.so' })       # a graphics driver of the player's own (driver/README.md); an older version's Java has no use for it
foreach ($l in @("$b\$LibDir\libmain.so", "$sdl\lib\arm64-v8a\libSDL3.so") + @($drv | ForEach-Object { "$b\$LibDir\$_" })) {
    Invoke-Tool 'strip' { & $strip.FullName --strip-unneeded -o "$w\lib\arm64-v8a\$(Split-Path $l -Leaf)" $l }
}

if ($Kit) { Copy-Item "$Kit\libkit_*.so" "$w\lib\arm64-v8a" }
if ($Small) { Copy-Item "$Small\libkit_python.so" "$w\lib\arm64-v8a" }
if ($Beside) { Invoke-Tool 'strip' { & $strip.FullName --strip-unneeded -o "$w\lib\arm64-v8a\libolder.so" $Beside } }

# added uncompressed: Android maps them straight from the app
function Finish-Apk([string]$base, [string]$apk) {
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open($base, 'Update')
try {
    $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, "$w\dex\classes.dex", 'classes.dex', 'Optimal')
    foreach ($l in @('libSDL3.so', 'libmain.so') + $drv + @(if ($Beside) { 'libolder.so' }) + @(if ($Kit) { 'libkit_clang.so', 'libkit_lld.so', 'libkit_python.so' }) + @(if ($Small) { 'libkit_python.so' })) { $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, "$w\lib\arm64-v8a\$l", "lib/arm64-v8a/$l", 'NoCompression') }
    if ($Small) { $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, "$Small\kit-undub.zip", 'assets/kit-undub.zip', 'NoCompression') }
    if ($Kit) { $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, "$Kit\kit.zip", 'assets/kit.zip', 'NoCompression'); $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, "$Kit\kit-stamp.txt", 'assets/kit-stamp.txt') }
} finally { $zip.Dispose() }
Invoke-Tool 'zipalign' { & "$bt\zipalign.exe" -f -P 16 4 $base "$w\aligned.apk" }

$key = "$keys\laststory.jks"; $pass = "$keys\pass.txt"
if (-not (Test-Path $key)) {
    [IO.File]::WriteAllText($pass, [guid]::NewGuid().ToString('N'))
    Invoke-Tool 'keytool' { & keytool.exe -genkeypair -keystore $key -storepass:file $pass -alias laststory -keyalg RSA -keysize 3072 -validity 12000 -dname 'CN=laststory port,O=local build' }
}
Invoke-Tool 'apksigner' { & "$bt\apksigner.bat" sign --ks $key --ks-pass "file:$pass" --ks-key-alias laststory --out $apk "$w\aligned.apk" }
Remove-Item "$apk.idsig" -ErrorAction SilentlyContinue

# checks
Invoke-Tool 'zipalign check' { & "$bt\zipalign.exe" -c -P 16 4 $apk }
Invoke-Tool 'apksigner verify' { & "$bt\apksigner.bat" verify --min-sdk-version 33 $apk }
}
Finish-Apk "$w\base.apk" $(if ($Kit) { "$out\laststory-android-$num.apk" } else { "$out\laststory.apk" }); Finish-Apk "$w\test.apk" "$out\laststory-test.apk"
Remove-Item $w -Recurse -Force
[IO.File]::WriteAllText("$out\version.txt", $name + "`n")
"laststory-test.apk: $([math]::Round((Get-Item "$out\laststory-test.apk").Length / 1MB, 1)) MB, version $name, $($list.Count) game files listed"
