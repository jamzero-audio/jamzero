# Packages the app and the plugins of the `windows` preset into dist/JamZero-<version>-windows-x64.zip, and checks what the zip holds.
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$version = [regex]::Match((Get-Content -Raw "$root/CMakeLists.txt"), 'project\(jamzero VERSION ([0-9.]+)').Groups[1].Value
if (-not $version) { throw "no version in CMakeLists.txt" }
$name = "JamZero-$version-windows-x64"
$stage = "$root/dist/$name"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage | Out-Null

# clap-wrapper puts each format in a folder of its own on Windows
Copy-Item "$root/build/windows/plugins/VST3/JamZero.vst3" $stage
Copy-Item "$root/build/windows/plugins/CLAP/JamZero.clap" $stage
Copy-Item "$root/build/windows/apps/desktop/JamZero.exe" $stage
@"
JamZero $version for Windows 10 or newer (64 bits). Not signed: Windows may warn about them.

App: JamZero.exe runs from any folder, nothing to install. Choose the audio device in Settings.
Plugins: copy them into your plugin folders, then restart your DAW:
  JamZero.vst3  ->  C:\Program Files\Common Files\VST3\
  JamZero.clap  ->  C:\Program Files\Common Files\CLAP\

Presets, models, impulses and tracks live in %APPDATA%\JamZero (created on first use).
"@ | Set-Content "$stage/INSTALL.txt"
Compress-Archive -Force $stage "$stage.zip"

Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::OpenRead("$stage.zip")
try {
    $zip.Entries | ForEach-Object { "{0,10}  {1}" -f $_.Length, $_.FullName }
    foreach ($file in "JamZero.vst3", "JamZero.clap", "JamZero.exe", "INSTALL.txt") {
        if (-not ($zip.Entries | Where-Object { $_.Name -eq $file -and $_.Length -gt 0 })) { throw "$file is missing from the zip" }
    }
} finally { $zip.Dispose() }
