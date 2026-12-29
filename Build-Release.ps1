# PEUSSOK release build: Peussok.exe, then the portable zip, the installer and the source zip.
#   -Runtime: a Peussok folder that already holds the runtime files that are not in this source (engine\, nvngx_dlssnr.dll,
#             data\Peussok\nvidia-vfg\, LICENSE, README.txt, 설명서.txt). Only those are taken from it, never its settings or logs.
#   -Out:     where the three files go.
# Needs toolchain\zig\zig.exe (zig 0.14.1, engine-src\tools\Get-Toolchain.ps1) and csc.exe of .NET Framework 4 (part of Windows).
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Runtime, [Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$V = [regex]::Match((Get-Content "$root\src\base.h" -Raw), 'APP_VERSION L"([^"]+)"').Groups[1].Value
if (-not $V) { throw 'APP_VERSION not found in src\base.h' }
$Z = Join-Path $root 'toolchain\zig\zig.exe'
if (-not (Test-Path $Z)) { $Z = Join-Path $root 'toolchain\zig-x86_64-windows-0.14.1\zig.exe' } # 1.0.5: where Get-Toolchain.ps1 puts it
if (-not (Test-Path $Z)) { throw 'zig.exe missing in toolchain\ (engine-src\tools\Get-Toolchain.ps1)' }
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path $csc)) { throw '.NET Framework 4 csc.exe missing' }
$env:ZIG_GLOBAL_CACHE_DIR = Join-Path $root 'toolchain\cache'
$b = Join-Path $root 'build'
New-Item -ItemType Directory -Force $b, $Out | Out-Null
"== PEUSSOK $V"

# 1. the program
Push-Location (Join-Path $root 'res'); & $Z rc app.rc ..\build\app.res; Pop-Location
if ($LASTEXITCODE) { throw 'resources' }
$libs = 'd3d11 dxgi d3dcompiler_47 dxguid strmiids ole32 oleaut32 uuid user32 gdi32 shell32 advapi32 avrt winmm ksuser pdh psapi d2d1 dwrite dwmapi mfuuid d3d12 wintrust crypt32 version comdlg32 windowscodecs'.Split(' ') | ForEach-Object { "-l$_" }
$libs += '-lbcrypt'
$srcs = (Get-ChildItem "$root\src\*.cpp").FullName
& $Z c++ -s -target x86_64-windows-gnu -std=c++17 -O2 -DPK_PUBLIC -municode '-Wl,--subsystem,windows' -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers @srcs "$b\app.res" -o "$b\Peussok.exe" @libs
if ($LASTEXITCODE) { throw 'Peussok.exe' }
"Peussok.exe {0} ({1:N0} bytes)" -f (Get-Item "$b\Peussok.exe").VersionInfo.FileVersion, (Get-Item "$b\Peussok.exe").Length

# 2. the program folder, as the portable version has it
$stage = Join-Path $b "stage\Peussok-$V"
if (Test-Path (Join-Path $b 'stage')) { Remove-Item (Join-Path $b 'stage') -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null
foreach ($f in 'LICENSE', 'LICENSE-EXCEPTION.txt', 'README.txt', '설명서.txt', 'nvngx_dlssnr.dll') { Copy-Item (Join-Path $Runtime $f) $stage }
robocopy (Join-Path $Runtime 'licenses') (Join-Path $stage 'licenses') /E /NFL /NDL /NJH /NJS /NP | Out-Null # MIT notices of the RTX 30 parts
robocopy (Join-Path $Runtime 'engine') (Join-Path $stage 'engine') /E /NFL /NDL /NJH /NJS /NP /XD dlssg-rtx30 /XF *.log *.bak *.bak-* *백업 *.lite | Out-Null # RTX 30 uses engines\dlssg too
# 1.0.4 (12-04): the game pictures for the benchmark (bench\game-*.jpg) are not shipped; without them the benchmark draws its own picture.
robocopy (Join-Path $Runtime 'data\Peussok\nvidia-vfg') (Join-Path $stage 'data\Peussok\nvidia-vfg') /E /NFL /NDL /NJH /NJS /NP | Out-Null
Copy-Item "$b\Peussok.exe" $stage
Copy-Item (Join-Path $Out "변경사항-$V.txt") $stage -ErrorAction SilentlyContinue
foreach ($doc in 'README.txt', '설명서.txt') {
  $p = Join-Path $stage $doc
  $t = [IO.File]::ReadAllText($p)
  [IO.File]::WriteAllText($p, ($t -replace '(PEUSSOK\)?) 1\.\d+\.\d+', "`$1 $V"), (New-Object Text.UTF8Encoding($doc -ne 'README.txt')))
}
Set-Content (Join-Path $stage 'portable.txt') "이 파일이 있으면 설정과 기록을 이 폴더의 data 안에 저장해요 (포터블).`r`nWith this file beside the program, settings and logs stay in its data folder." -Encoding UTF8

# 3. portable zip
$portable = Join-Path $Out "Peussok-$V-portable.zip"
if (Test-Path $portable) { Remove-Item $portable }
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $portable, [IO.Compression.CompressionLevel]::Optimal, $true)
"portable: {0:N0} MB" -f ((Get-Item $portable).Length / 1MB)

# 12-23: the installer has the version in its own files; 1.1.8 to 1.2.0 were still shown as 1.1.1 in the list of installed apps
foreach ($f in 'Setup.cs', 'Uninstall.cs') { if (-not (Select-String -Path "$root\installer\$f" -SimpleMatch "$V.0" -Quiet)) { throw "installer\$f is not version $V" } }
if (-not (Select-String -Path "$root\installer\Setup.cs" -SimpleMatch "Version = `"$V`"" -Quiet)) { throw "installer\Setup.cs is not version $V" }
# 4. installer: the same folder without portable.txt; the VFG runtime as "nvidia-vfg\" (it goes to %LOCALAPPDATA%\Peussok)
$inst = Join-Path $b 'stage\install'
New-Item -ItemType Directory -Force $inst | Out-Null
robocopy $stage $inst /E /NFL /NDL /NJH /NJS /NP /XD data /XF portable.txt | Out-Null
robocopy (Join-Path $stage 'data\Peussok\nvidia-vfg') (Join-Path $inst 'nvidia-vfg') /E /NFL /NDL /NJH /NJS /NP | Out-Null
& $csc /nologo /codepage:65001 /target:winexe /optimize+ "/win32icon:$root\res\app.ico" "/out:$inst\Uninstall.exe" /r:System.Windows.Forms.dll "$root\installer\Uninstall.cs" "$root\installer\Common.cs"
if ($LASTEXITCODE) { throw 'Uninstall.exe' }
$payload = Join-Path $b 'stage\payload.zip'
[IO.Compression.ZipFile]::CreateFromDirectory($inst, $payload, [IO.Compression.CompressionLevel]::Optimal, $false)
$setup = Join-Path $Out "PeussokSetup-$V.exe"
& $csc /nologo /codepage:65001 /target:winexe /optimize+ "/win32icon:$root\res\app.ico" "/out:$setup" "/resource:$payload,payload.zip" /r:System.Windows.Forms.dll /r:System.Drawing.dll /r:System.IO.Compression.dll "$root\installer\Setup.cs" "$root\installer\Common.cs"
if ($LASTEXITCODE) { throw 'PeussokSetup.exe' }
"installer: {0:N0} MB" -f ((Get-Item $setup).Length / 1MB)

# 5. source (without the toolchain and what is built)
$short = Join-Path $env:TEMP 'pksrc' # third_party paths are long: a short staging folder keeps them under 260 characters
if (Test-Path $short) { Remove-Item $short -Recurse -Force }
$src = Join-Path $short "peussok-src-$V"
# 1.0.4 (12-03): whole paths. A bare name also left out every folder of that name below (engine-src\engine: the engine's own
# source; toolchain\zig\lib\std\Build in a kit zipped the same way, so zig could not build)
$skip = 'toolchain', 'build', 'dist', 'engine', 'data', 'bench', 'engine-src\toolchain', 'engine-src\build', 'res\toolchain' | ForEach-Object { Join-Path $root $_ }
robocopy $root $src /E /NFL /NDL /NJH /NJS /NP /XD @skip /XF nvngx_dlssnr.dll *.bak *.bak-* *백업 | Out-Null # the runtime files beside the source stay out
$srczip = Join-Path $Out "peussok-src-$V.zip"
if (Test-Path $srczip) { Remove-Item $srczip }
[IO.Compression.ZipFile]::CreateFromDirectory($src, $srczip, [IO.Compression.CompressionLevel]::Optimal, $true)
"source: {0:N1} MB" -f ((Get-Item $srczip).Length / 1MB)
Remove-Item (Join-Path $b 'stage'), $short -Recurse -Force
Get-ChildItem $Out | ForEach-Object { "{0,-40} {1,12:N0}  {2}" -f $_.Name, $_.Length, (Get-FileHash $_.FullName).Hash.Substring(0, 16) }
