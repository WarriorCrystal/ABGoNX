<#
Builds the PC and Switch versions from your own copy of the game's APK (v1.8.7, see README.md).

  .\build.ps1 -Apk path\to\game.apk                       PC and Switch (NRO)
  .\build.ps1 -Apk path\to\game.apk -Target pc            PC only
  .\build.ps1 -Apk path\to\game.apk -Keys path\to\prod.keys   also the installable Switch NSP
  .\build.ps1 -Apk path\to\game.apk -Content path\to\files    content from an installed copy, not data.save

Everything it downloads or makes stays in this folder: tools\ (toolchains), work\ (what comes from your
APK, the Ghidra project), port\gen\ (the recompiled engine), port\build\ and dist\ (the results).
Steps already done are skipped on the next run; -Clean redoes them all (the toolchains are kept).
#>
param(
    [Parameter(Mandatory)][string]$Apk,
    [ValidateSet('all', 'pc', 'switch')][string]$Target = 'all',
    [string]$Keys,
    [string]$Content,
    [switch]$Clean
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$Root = $PSScriptRoot
$Tools = Join-Path $Root 'tools'
$Work = Join-Path $Root 'work'
$Port = Join-Path $Root 'port'
$Dist = Join-Path $Root 'dist'
$Scripts = Join-Path $Root 'scripts'
$Pc = $Target -ne 'switch'
$Switch = $Target -ne 'pc'

# libABK.so of v1.8.7 (armeabi-v7a). Every address the port uses belongs to this exact build.
$LibSha256 = '01315DFD604D063FDDCCD3DA2F94732DF325278CD9EFF027F8FF0CEE5ACA5771'

# pinned toolchains
$Downloads = @{
    LlvmMingw = 'https://github.com/mstorsjo/llvm-mingw/releases/download/20261202/llvm-mingw-20261202-ucrt-x86_64.zip'
    Sdl2      = 'https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-devel-2.32.10-mingw.zip'
    Ghidra    = 'https://github.com/NationalSecurityAgency/ghidra/releases/download/Ghidra_12.2_build/ghidra_12.2_PUBLIC_20261016.zip'
    Jdk       = 'https://api.adoptium.net/v3/binary/latest/25/ga/windows/x64/jdk/hotspot/normal/eclipse'
    Msys2     = 'https://github.com/msys2/msys2-installer/releases/download/nightly-x86_64/msys2-base-x86_64-latest.sfx.exe'
    HacBrew   = 'https://github.com/rlaphoenix/hacBrewPack/archive/745b16ecfc9ce055743067d200572204cb2aac6c.zip'
}

function Step([string]$Text) { Write-Host ''; Write-Host "==> $Text" -ForegroundColor Cyan }
function Fail([string]$Text) { Write-Host "ERROR: $Text" -ForegroundColor Red; exit 1 }

# Runs a native program; stops the build if it fails. Its stderr is not treated as an error by itself.
function Run([string]$Exe, [string[]]$Arguments, [string]$Log, [switch]$MayFail) {
    $eap = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try {
        if ($Log) { & $Exe @Arguments *> $Log } else { & $Exe @Arguments }
        $code = $LASTEXITCODE
    } finally { $ErrorActionPreference = $eap }
    if ($code -ne 0 -and -not $MayFail) {
        if ($Log) { Get-Content $Log -Tail 30 | Write-Host }
        Fail "$([IO.Path]::GetFileName($Exe)) failed (exit code $code)$(if ($Log) { ", log: $Log" })"
    }
}

# Copies a folder tree (robocopy: exit codes below 8 mean success).
function CopyTree([string]$From, [string]$To) {
    & "$env:SystemRoot\System32\robocopy.exe" $From $To /E /NJH /NJS /NFL /NDL /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { Fail "copying $From to $To failed (robocopy $LASTEXITCODE)" }
    $global:LASTEXITCODE = 0
}

# Runs a command in MSYS2's bash, in a given folder. The command goes through a script file: Windows
# PowerShell 5.1 does not quote arguments with double quotes in them correctly for native programs.
function PosixPath([string]$Path) { $p = $Path -replace '\\', '/'; if ($p -match '^([A-Za-z]):(.*)$') { $p = '/' + $Matches[1].ToLower() + $Matches[2] }; return $p }
function Bash([string]$Dir, [string]$Command, [string]$Log, [switch]$MayFail) {
    $env:MSYSTEM = 'MSYS'; $env:CHERE_INVOKING = '1'
    $sh = Join-Path $Work 'step.sh'
    [IO.File]::WriteAllText($sh, "set -e`ncd '$(PosixPath $Dir)'`n$Command`n")
    Run (Join-Path $Tools 'msys64\usr\bin\bash.exe') @('-l', (PosixPath $sh)) $Log -MayFail:$MayFail
}

function Download([string]$Url, [string]$Name) {
    $dl = Join-Path $Tools 'dl'
    New-Item -ItemType Directory -Force $dl | Out-Null
    $file = Join-Path $dl $Name
    if (-not (Test-Path $file)) {
        Write-Host "    downloading $Name"
        Run "$env:SystemRoot\System32\curl.exe" @('-L', '-f', '--retry', '3', '-o', "$file.part", $Url)
        Move-Item "$file.part" $file -Force
    }
    return $file
}

# Unpacks a .zip into $Into and renames the single top folder it contains to $As.
function Unzip([string]$Zip, [string]$As) {
    $tmp = Join-Path $Tools 'unpack.tmp'
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
    New-Item -ItemType Directory $tmp | Out-Null
    Run "$env:SystemRoot\System32\tar.exe" @('-xf', $Zip, '-C', $tmp)
    $top = @(Get-ChildItem $tmp)
    $src = if ($top.Count -eq 1 -and $top[0].PSIsContainer) { $top[0].FullName } else { $tmp }
    Move-Item $src (Join-Path $Tools $As)
    if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
}

# ---------------------------------------------------------------------------------------------- checks
if (-not (Test-Path $Apk)) { Fail "no APK at $Apk" }
$Apk = (Resolve-Path $Apk).Path
if ($Keys) { if (-not (Test-Path $Keys)) { Fail "no keys file at $Keys" }; $Keys = (Resolve-Path $Keys).Path; $Switch = $true }
if ($Content) { if (-not (Test-Path (Join-Path $Content 'data'))) { Fail "$Content has no data folder (give the game's files folder)" }; $Content = (Resolve-Path $Content).Path }
if ($Root -match ' ') { Fail "the folder path has a space in it ($Root): move the project to a path without spaces" }
$mem = (Get-CimInstance Win32_ComputerSystem).TotalPhysicalMemory / 1GB
if ($mem -lt 15) { Write-Host "warning: $([int]$mem) GB of RAM; Ghidra and the compilers want 16 GB" -ForegroundColor Yellow }
New-Item -ItemType Directory -Force $Tools, $Work | Out-Null

# ---------------------------------------------------------------------------------------------- toolchains
Step 'Toolchains (first run only; about 3 GB of downloads)'
$Java = Join-Path $Tools 'jdk\bin\java.exe'
if (-not (Test-Path $Java)) { Unzip (Download $Downloads.Jdk 'jdk25.zip') 'jdk' }   # Ghidra 12.2 needs Java 25
$Ghidra = Join-Path $Tools 'ghidra_12.2_PUBLIC'
if (-not (Test-Path $Ghidra)) {
    Unzip (Download $Downloads.Ghidra 'ghidra_12.2.zip') 'ghidra_12.2_PUBLIC'
    # keep Ghidra's settings, cache and temp files in tools\ghidra_home, not in AppData
    $gh = (Join-Path $Tools 'ghidra_home') -replace '\\', '/'
    Add-Content (Join-Path $Ghidra 'support\launch.properties') "`nVMARGS=-Dapplication.settingsdir=$gh/settings`nVMARGS=-Dapplication.cachedir=$gh/cache`nVMARGS=-Dapplication.tempdir=$gh/temp"
}
if (-not (Test-Path (Join-Path $Tools 'llvm-mingw\bin\clang.exe'))) { Unzip (Download $Downloads.LlvmMingw 'llvm-mingw.zip') 'llvm-mingw' }
if ($Pc -and -not (Test-Path (Join-Path $Tools 'SDL2-2.32.10'))) { Unzip (Download $Downloads.Sdl2 'SDL2-devel-2.32.10-mingw.zip') 'SDL2-2.32.10' }
$Msys = Join-Path $Tools 'msys64'
if (-not (Test-Path (Join-Path $Msys 'usr\bin\bash.exe'))) {
    $sfx = Download $Downloads.Msys2 'msys2-base.sfx.exe'
    Run $sfx @('-y', "-o$Tools\")
    Bash $Root 'true'                                              # first start: sets up the keyring
    Bash $Root 'pacman -Syuu --noconfirm' (Join-Path $Work 'msys2_update1.log') -MayFail   # ends itself after updating MSYS2's core
    Bash $Root 'pacman -Syuu --noconfirm' (Join-Path $Work 'msys2_update2.log')
}
# Python with Pillow (scripts, icons), ANGLE (GLES2 for the PC build), make (hacBrewPack)
Bash $Root 'pacman -S --noconfirm --needed make mingw-w64-ucrt-x86_64-python mingw-w64-ucrt-x86_64-python-pillow mingw-w64-ucrt-x86_64-angleproject' (Join-Path $Work 'msys2_packages.log')
$Python = Join-Path $Msys 'ucrt64\bin\python.exe'
if ($Switch -and -not (Test-Path (Join-Path $Msys 'opt\devkitpro\devkitA64\bin\aarch64-none-elf-gcc.exe'))) {
    Write-Host '    devkitPro (devkitA64, libnx, SDL2, mesa for Switch)'
    $dkp = @(
        'grep -q "^\[dkp-libs\]" /etc/pacman.conf || {',
        '  pacman-key --recv BC26F752D25B92CE272E0F44F7FD5492264BB9D0 --keyserver keyserver.ubuntu.com &&',
        '  pacman-key --lsign BC26F752D25B92CE272E0F44F7FD5492264BB9D0 &&',
        '  pacman -U --noconfirm https://pkg.devkitpro.org/devkitpro-keyring.pkg.tar.zst &&',
        '  printf "\n[dkp-libs]\nServer = https://pkg.devkitpro.org/packages\n\n[dkp-windows]\nServer = https://pkg.devkitpro.org/packages/windows/\$arch/\n" >> /etc/pacman.conf; } &&',
        'pacman -Sy --noconfirm &&',
        'pacman -S --noconfirm --needed devkitA64 libnx switch-tools general-tools devkita64-binutils switch-pkg-config devkit-env switch-sdl2 switch-mesa switch-libdrm_nouveau switch-zlib'
    ) -join ' '
    Bash $Root $dkp (Join-Path $Work 'devkitpro.log')
}
if ($Keys -and -not (Test-Path (Join-Path $Tools 'hacbrewpack.exe'))) {
    Write-Host '    hacBrewPack (builds the NSP)'
    Unzip (Download $Downloads.HacBrew 'hacBrewPack.zip') 'hacBrewPack-src'
    $src = Join-Path $Tools 'hacBrewPack-src'
    Copy-Item (Join-Path $src 'config.mk.template') (Join-Path $src 'config.mk') -ErrorAction SilentlyContinue
    Bash $src ('export PATH="' + (PosixPath $Tools) + '/llvm-mingw/bin:$PATH" && make CC=x86_64-w64-mingw32-clang') (Join-Path $Work 'hacbrewpack.log')
    Copy-Item (Join-Path $src 'hacbrewpack.exe') $Tools
}

# ---------------------------------------------------------------------------------------------- your APK
Step 'Reading the APK'
$stamp = Join-Path $Work 'apk.stamp'
$apkId = "$((Get-Item $Apk).Length) $((Get-Item $Apk).LastWriteTimeUtc.Ticks)"
if ($Clean -or -not (Test-Path $stamp) -or (Get-Content $stamp) -ne $apkId) {
    foreach ($d in 'assets', 'content', 'ghidra') { $p = Join-Path $Work $d; if (Test-Path $p) { Remove-Item -Recurse -Force $p } }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($Apk)
    try {
        $lib = $zip.GetEntry('lib/armeabi-v7a/libABK.so')
        if (-not $lib) { Fail 'this APK has no lib/armeabi-v7a/libABK.so: is it Angry Birds Go! v1.8.7?' }
        [IO.Compression.ZipFileExtensions]::ExtractToFile($lib, (Join-Path $Work 'libABK.so'), $true)
        $hash = (Get-FileHash (Join-Path $Work 'libABK.so') -Algorithm SHA256).Hash
        if ($hash -ne $LibSha256) { Fail "this APK's libABK.so is not v1.8.7's (SHA-256 $hash)" }
        $icon = $zip.GetEntry('res/drawable-xxxhdpi-v4/app_icon.png')
        if ($icon) { [IO.Compression.ZipFileExtensions]::ExtractToFile($icon, (Join-Path $Work 'app_icon.png'), $true) }
        $n = 0
        foreach ($e in $zip.Entries) {
            if (-not $e.FullName.StartsWith('assets/') -or $e.FullName.EndsWith('/')) { continue }
            $rel = $e.FullName.Substring(7)
            if ($rel -eq 'data.save') { [IO.Compression.ZipFileExtensions]::ExtractToFile($e, (Join-Path $Work 'data.save'), $true); continue }
            $dst = Join-Path (Join-Path $Work 'assets') ($rel -replace '/', '\')
            New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $dst, $true)
            $n++
        }
        Write-Host "    libABK.so is v1.8.7's; $n asset files"
    } finally { $zip.Dispose() }
    Set-Content $stamp $apkId
}

Step 'Game content (karts, tracks, characters, music)'
$files = Join-Path $Work 'content\data\data\com.rovio.angrybirdsgo\files'
if (-not (Test-Path (Join-Path $files 'data'))) {
    if ($Content) {
        New-Item -ItemType Directory -Force $files | Out-Null
        foreach ($i in 'data', 'avatarAssets', 'assets.xal_remote', 'cache_assets.xal') {
            $p = Join-Path $Content $i
            if (Test-Path $p) { Copy-Item -Recurse -Force $p $files }
        }
    } elseif (Test-Path (Join-Path $Work 'data.save')) {
        Run $Java @((Join-Path $Scripts 'ExtractContent.java'), (Join-Path $Work 'data.save'), (Join-Path $Work 'content'))
    } else {
        Fail 'this APK has no assets/data.save with the downloadable content; give the content with -Content (see README.md)'
    }
}
$dataSave = Join-Path $Work 'data.save'
if (Test-Path $dataSave) { Remove-Item $dataSave }

Step 'Icons'
if (Test-Path (Join-Path $Work 'app_icon.png')) {
    New-Item -ItemType Directory -Force (Join-Path $Port 'switch'), (Join-Path $Port 'pc') | Out-Null
    Run $Python @((Join-Path $Scripts 'make_icons.py'), (Join-Path $Work 'app_icon.png'), (Join-Path $Port 'pc\abgo.ico'), (Join-Path $Port 'switch\icon.jpg'))
}

# ---------------------------------------------------------------------------------------------- recompile
$env:JAVA_HOME = Join-Path $Tools 'jdk'
$env:GHIDRA_MAXMEM = '8G'
$headless = Join-Path $Ghidra 'support\analyzeHeadless.bat'
$proj = Join-Path $Work 'ghidra'
Step 'Ghidra analysis of libABK.so (about 5 minutes)'
if ($Clean -and (Test-Path $proj)) { Remove-Item -Recurse -Force $proj }
if (-not (Test-Path (Join-Path $proj 'ABGO.gpr'))) {
    New-Item -ItemType Directory -Force $proj | Out-Null
    Run $headless @($proj, 'ABGO', '-import', (Join-Path $Work 'libABK.so'), '-overwrite') (Join-Path $Work 'ghidra_analysis.log')
}

Step 'Translating the engine to C (about 15 minutes)'
$gen = Join-Path $Port 'gen'
$inputs = @(Join-Path $Port 'hooks.txt')
foreach ($f in 'ghidra\Recompile.java', 'regcache.py', 'elf_imports.py', 'landing_pads.py') { $inputs += Join-Path $Scripts $f }
$genId = ($inputs | ForEach-Object { (Get-FileHash $_).Hash }) -join ' '
$genStamp = Join-Path $gen 'inputs.stamp'
if ($Clean -or -not (Test-Path $genStamp) -or (Get-Content $genStamp) -ne $genId) {
    $stage = Join-Path $Port 'gen.staging'
    if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
    Run $Python @((Join-Path $Scripts 'landing_pads.py'), (Join-Path $Work 'libABK.so'), (Join-Path $Port 'landing_pads.txt'))
    Run $headless @($proj, 'ABGO', '-process', 'libABK.so', '-noanalysis', '-readOnly', '-scriptPath', (Join-Path $Scripts 'ghidra'),
                    '-postScript', 'Recompile.java', 'ALL', $stage, 'image') (Join-Path $Work 'recompile.log')
    if (-not (Test-Path (Join-Path $stage 'report.txt'))) { Fail "the translator made no output, see $Work\recompile.log" }
    Run $Python @((Join-Path $Scripts 'elf_imports.py'), (Join-Path $Work 'libABK.so'), (Join-Path $stage 'imports.txt'))
    $funcs = @(Get-ChildItem $stage -Filter 'funcs_*.c' | ForEach-Object FullName)
    Run $Python (@((Join-Path $Scripts 'regcache.py')) + $funcs) (Join-Path $Work 'regcache.log')
    if (Test-Path $gen) { Remove-Item -Recurse -Force $gen }
    Move-Item $stage $gen
    Set-Content $genStamp $genId
}

# ---------------------------------------------------------------------------------------------- build
if ($Pc) {
    Step 'Building for PC'
    Bash $Port 'bash build_gen.sh win64' (Join-Path $Work 'build_gen_win64.log')
    Bash $Port 'bash build_host.sh win64' (Join-Path $Work 'build_host_win64.log')
    Step 'Putting the PC version together in dist\pc'
    $d = Join-Path $Dist 'pc'
    New-Item -ItemType Directory -Force $d, (Join-Path $d 'gen') | Out-Null
    Copy-Item (Join-Path $Port 'build\win64\*.exe'), (Join-Path $Port 'build\win64\*.dll') $d -Force
    foreach ($f in 'image.bin', 'imports.txt', 'image_map.txt') { Copy-Item (Join-Path $gen $f) (Join-Path $d 'gen') -Force }
    CopyTree (Join-Path $Work 'assets') (Join-Path $d 'assets')
    CopyTree (Join-Path $Work 'content') (Join-Path $d 'fs')
}
if ($Switch) {
    Step 'Building for Switch'
    Bash $Port 'bash build_gen.sh switch' (Join-Path $Work 'build_gen_switch.log')
    Bash $Port 'bash build_switch.sh romfs' (Join-Path $Work 'build_switch.log')
    $d = Join-Path $Dist 'switch'
    New-Item -ItemType Directory -Force $d | Out-Null
    Copy-Item (Join-Path $Port 'build\switch\abgo.nro') $d -Force
    if ($Keys) {
        Step 'Packing the Switch NSP'
        Bash $Port ('bash build_nsp.sh "' + (PosixPath $Keys) + '"') (Join-Path $Work 'build_nsp.log')
        Copy-Item (Join-Path $Port 'build\switch\abgo.nsp') $d -Force
    }
}

Step 'Done'
if ($Pc) { Write-Host "    PC:     $Dist\pc\abgo.exe (keep the folder together)" }
if ($Switch) { Write-Host "    Switch: $Dist\switch\abgo.nro$(if ($Keys) { ' and abgo.nsp' })" }
