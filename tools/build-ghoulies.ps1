# Builds the game in one go from the source, as the build scripts of
# ApbArcade--QilinRecomp and PunchOutWii--QilinRecomp do: the recompiler, the lift of your disc's
# default.xbe, then the game. Run it again after a `git pull`: only what
# changed is rebuilt (the lift leaves unchanged files alone).
#
#   powershell -ExecutionPolicy Bypass -File tools\build-ghoulies.ps1 [-Disc <folder>] [-Run] [-Pull] [-ChooseDisc] [-Play]
#
# On Windows, "Play Ghoulies.bat" and "Update Ghoulies.bat" in the project's
# folder run it for you: double-click them. It needs Visual Studio 2022
# 17.10 or newer, or Visual Studio 2026 (with "Desktop development with
# C++"), and finds its CMake and Git itself, from any window. With no -Disc
# it uses the folder it used last (build-game\disc-folder.txt), else asks
# with a folder picker: the extracted disc, the folder holding default.xbe,
# checked with `qilin identify` before it is lifted. -Run starts the game
# after; -Pull fetches the latest code first; -Play starts it straight away
# if it's already built. The game's messages go to build-game\run.log and
# build-game\run-errors.log.
param(
    [string]$Disc = "",
    [switch]$Run,
    [switch]$Pull,
    [switch]$ChooseDisc,
    [switch]$Play
)
$ErrorActionPreference = "Stop"
trap {
    Write-Host ""
    Write-Host "Stopped: $_" -ForegroundColor Red
    exit 1
}
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build-game"
$gen = Join-Path $build "gen"
$discFile = Join-Path $build "disc-folder.txt"

# As UTF-8, as it is written: Windows PowerShell would otherwise read a file
# without a byte order mark (PowerShell 7 writes none) in the system's code
# page, and a folder with an accented letter wouldn't be found.
function Read-GameSelection([string]$path) {
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        return ([string](Get-Content -LiteralPath $path -Raw -Encoding UTF8)).Trim()
    }
    return ""
}

# Start-Process joins ArgumentList into one command line. Escape backslashes
# before the closing quote so a directory root is passed intact.
function Quote-GamePath([string]$path) {
    '"' + [regex]::Replace($path, '(\\+)$', '$1$1') + '"'
}

# The CMake generator for a Visual Studio product line (vswhere's
# catalog_productLineVersion); none for one this script doesn't know, and
# CMake picks the newest Visual Studio itself.
function Get-VsGenerator([string]$productLine) {
    switch ($productLine) {
        "2022" { return "Visual Studio 17 2022" }
        "2026" { return "Visual Studio 18 2026" }
    }
    return ""
}

# A disc image rather than the extracted disc: the source build runs the
# game from the extracted folder.
function Test-DiscImage([string]$path) {
    (Test-Path -LiteralPath $path -PathType Leaf) -and ([IO.Path]::GetExtension($path) -in @(".iso", ".xiso"))
}

# One file by two paths: the same path, or (a project folder reached through
# a link) a file with the same times.
function Test-SameFile([string]$a, [string]$b) {
    if ($a.Replace('\', '/') -eq $b.Replace('\', '/')) { return $true }
    if (-not (Test-Path -LiteralPath $a -PathType Leaf) -or -not (Test-Path -LiteralPath $b -PathType Leaf)) { return $false }
    $x = Get-Item -LiteralPath $a -Force
    $y = Get-Item -LiteralPath $b -Force
    return $x.CreationTimeUtc -eq $y.CreationTimeUtc -and $x.LastWriteTimeUtc -eq $y.LastWriteTimeUtc
}

# Why a build folder's CMakeCache.txt can't be used any more, or nothing:
# CMake refuses one whose project folder was moved or renamed, or whose
# Visual Studio was removed since.
function Get-StaleCacheReason([string]$build, [string]$root) {
    $cache = Join-Path $build "CMakeCache.txt"
    if (-not (Test-Path -LiteralPath $cache -PathType Leaf)) { return "" }
    $said = @{}
    foreach ($line in (Get-Content -LiteralPath $cache -Encoding UTF8)) {
        if ($line -match '^(CMAKE_HOME_DIRECTORY|CMAKE_CACHEFILE_DIR|CMAKE_GENERATOR_INSTANCE):INTERNAL=(.+)$') { $said[$Matches[1]] = $Matches[2] }
    }
    foreach ($place in @(@("CMAKE_HOME_DIRECTORY", $root, "CMakeLists.txt"), @("CMAKE_CACHEFILE_DIR", $build, "CMakeCache.txt"))) {
        $was = $said[$place[0]]
        if ($was -and -not (Test-SameFile "$was/$($place[2])" "$($place[1])/$($place[2])")) { return "the project folder was moved (it was built at $was)" }
    }
    $instance = $said["CMAKE_GENERATOR_INSTANCE"]
    if ($instance -and -not (Test-Path -LiteralPath $instance)) { return "the Visual Studio it was made with ($instance) isn't there any more" }
    return ""
}

# Runs a program for its exit code ($LASTEXITCODE) and returns what it said.
# Windows PowerShell makes an error of each line written to a redirected
# error stream, which "Stop" would end the script with.
function Invoke-Quietly([string]$program, [string[]]$arguments) {
    $ErrorActionPreference = "Continue"
    return ((& $program @arguments 2>&1 | ForEach-Object { "$_" }) -join "`n").Trim()
}

$log = Join-Path $build "run.log"
$errors = Join-Path $build "run-errors.log"
$onWindows = ($PSVersionTable.PSEdition -eq "Desktop") -or $IsWindows   # Windows PowerShell 5.1 has no $IsWindows
$exe = if ($onWindows) { ".exe" } else { "" }

function Find-Built([string]$name) {
    @((Join-Path $build "Release/$name$exe"), (Join-Path $build "$name$exe")) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } |
        ForEach-Object { [IO.Path]::GetFullPath($_) } | Select-Object -First 1
}

# The game, if this build of it is running (Windows: its log files are open
# and its program can't be replaced while it runs).
function Get-RunningGame([string]$game) {
    if (-not $onWindows -or -not $game) { return $null }
    $full = [IO.Path]::GetFullPath($game)
    Get-Process -Name ([IO.Path]::GetFileNameWithoutExtension($full)) -ErrorAction SilentlyContinue |
        Where-Object { try { $_.Path -and [string]::Equals([IO.Path]::GetFullPath($_.Path), $full, [StringComparison]::OrdinalIgnoreCase) } catch { $false } } |
        Select-Object -First 1
}

# Start-Process reads its folder and redirect paths as wildcards, so a
# project folder with [ or ] in its name matches nothing there: paths are
# given escaped, and a log file must exist first for its escaped name to
# resolve. Windows PowerShell also reads the output's path unescaped when
# the errors are redirected too, so on Windows cmd.exe redirects both.
function Get-LiteralPattern([string]$path) { [Management.Automation.WildcardPattern]::Escape($path) }

function Start-Game([string]$game, [string]$disc) {
    if (Get-RunningGame $game) {
        Write-Host "Grabbed by the Ghoulies is already running." -ForegroundColor Yellow
        return
    }
    $xbe = Join-Path $disc "default.xbe"
    $arguments = @((Quote-GamePath $game), "--game-dir", (Quote-GamePath $disc), (Quote-GamePath $xbe)) -join " "
    if ($onWindows) {
        Start-Process -FilePath $env:ComSpec -ArgumentList "/d /s /c `"$arguments >`"$log`" 2>`"$errors`"`"" `
            -WorkingDirectory (Get-LiteralPattern (Split-Path -Parent $game)) -WindowStyle Hidden
        Write-Host "The game's messages go to $log and $errors"
    } else {
        Set-Content -LiteralPath $log -Value $null
        Start-Process -FilePath $game -ArgumentList @("--game-dir", (Quote-GamePath $disc), (Quote-GamePath $xbe)) `
            -RedirectStandardOutput (Get-LiteralPattern $log)
        Write-Host "The game's messages go to $log"
    }
}

# The extracted disc's folder, from a folder picker (Windows; elsewhere -Disc says it).
function Select-DiscFolder {
    if (-not $onWindows) { throw "give the extracted disc with -Disc <folder>" }
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = "Choose your extracted Grabbed by the Ghoulies disc: the folder that holds default.xbe"
    $dialog.ShowNewFolderButton = $false
    $owner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true }   # else the dialog can open behind the console
    try { $answer = $dialog.ShowDialog($owner) } finally { $owner.Dispose(); $dialog.Dispose() }
    if ($answer -ne [System.Windows.Forms.DialogResult]::OK) { throw "no disc folder chosen" }
    return $dialog.SelectedPath
}

# Until it is a folder holding default.xbe: says what's wrong with the one
# given, then asks for another.
function Resolve-DiscFolder([string]$folder) {
    # default.xbe itself, given for its folder.
    if ($folder -and [IO.Path]::GetFileName($folder) -eq "default.xbe" -and (Test-Path -LiteralPath $folder -PathType Leaf)) {
        $folder = [IO.Path]::GetDirectoryName((Resolve-Path -LiteralPath $folder).ProviderPath)
    }
    while (-not $folder -or -not (Test-Path -LiteralPath (Join-Path $folder "default.xbe") -PathType Leaf)) {
        if ($folder -and (Test-DiscImage $folder)) {
            Write-Host "$folder is an Xbox disc image: the source build takes the extracted disc. Extract it (extract-xiso, xdvdfs, or this project's 'qilin extract <image> --out <folder>') and choose that folder." -ForegroundColor Yellow
        } elseif ($folder) {
            Write-Host "$folder has no default.xbe: choose the extracted disc's folder (it holds default.xbe, bundles, xwavebank and the rest)." -ForegroundColor Yellow
        }
        $folder = Select-DiscFolder
    }
    # A whole path, without a separator at the end (a drive's root keeps it).
    $folder = (Resolve-Path -LiteralPath $folder).ProviderPath
    if ($folder.Length -gt 3) { $folder = $folder.TrimEnd('\', '/') }
    return $folder
}

if ($Play -and -not $Disc -and -not $ChooseDisc -and -not $Pull) {
    $built = Find-Built "qilin_run"
    $last = Read-GameSelection $discFile
    if ($built -and $last -and (Test-Path -LiteralPath (Join-Path $last "default.xbe") -PathType Leaf)) {
        Start-Game $built $last
        exit 0
    }
    if ($built -and $last) {
        Write-Host "The disc folder used last, $last, has no default.xbe any more (moved or deleted): choose it again." -ForegroundColor Yellow
        $ChooseDisc = $true
    } elseif ($built) {
        Write-Host "Choose your extracted disc's folder." -ForegroundColor Yellow
    } else {
        Write-Host "Grabbed by the Ghoulies isn't built yet: building it now. The first build takes 10 to 40 minutes."
    }
}
if ($Play) { $Run = $true }

function Invoke-Step([string]$what, [string]$program, [string[]]$arguments) {
    Write-Host "== $what" -ForegroundColor Cyan
    & $program @arguments
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

# CMake and Git: on the PATH, else the ones Visual Studio installs, else the usual places.
function Add-Tool([string]$name, [string[]]$folders) {
    if (Get-Command $name -ErrorAction SilentlyContinue) { return $true }
    foreach ($f in $folders) {
        if ($f -and (Test-Path -LiteralPath (Join-Path $f "$name.exe"))) {
            $env:PATH = "$f;$env:PATH"
            return $true
        }
    }
    return $false
}
$stale = Get-StaleCacheReason $build $root
if ($stale) {
    Write-Host "Setting the build up again: $stale." -ForegroundColor Yellow
    # CMake's own files only: the recompiled code and the chosen disc stay.
    $old = @((Join-Path $build "CMakeCache.txt"), (Join-Path $build "CMakeFiles"))
    $old += @(Get-ChildItem -LiteralPath (Join-Path $build "_deps") -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -like "*-subbuild" } | ForEach-Object { $_.FullName })
    foreach ($path in $old) {
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
    }
}
$generator = ""
if ($onWindows) {
    $vs = ""
    $vsLine = ""
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path -LiteralPath $vswhere) {
        # The newest Visual Studio with the C++ compiler, 2022 17.10 or later: one
        # without "Desktop development with C++" can't build, and CMake's own
        # choice could be it.
        $vsArgs = @("-latest", "-products", "*", "-version", "[17.10,", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64")
        $vs = & $vswhere @vsArgs -property installationPath | Select-Object -First 1
        $vsLine = & $vswhere @vsArgs -property catalog_productLineVersion | Select-Object -First 1
        if (-not $vs) {
            $other = & $vswhere -latest -products * -property displayName | Select-Object -First 1
            $otherVersion = & $vswhere -latest -products * -property installationVersion | Select-Object -First 1
            if ($other) {
                throw "$other ($otherVersion) can't build the game: it needs Visual Studio 2022 17.10 or newer with 'Desktop development with C++'. Add that (and update it) in the Visual Studio Installer."
            }
        }
    }
    $ide = if ($vs) { Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft" } else { "" }
    $haveCmake = Add-Tool "cmake" @($(if ($ide) { Join-Path $ide "CMake\CMake\bin" }), (Join-Path $env:ProgramFiles "CMake\bin"))
    $haveGit = Add-Tool "git" @((Join-Path $env:ProgramFiles "Git\cmd"), $(if ($ide) { Join-Path $ide "TeamFoundation\Team Explorer\Git\cmd" }))
    if (-not $vs) { throw "Visual Studio 2022 (17.10 or newer) or 2026 wasn't found. Install it (the free Community edition) with 'Desktop development with C++'." }
    if (-not $haveCmake) { throw "CMake wasn't found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'." }
    if ($Pull -and -not $haveGit) { throw "Git wasn't found. Install Git for Windows (git-scm.com), or add 'Git for Windows' in the Visual Studio Installer." }
    $generator = Get-VsGenerator $vsLine
    # An older CMake on the PATH may not know the newest Visual Studio: its own CMake does.
    if ($generator -and -not (Test-Path -LiteralPath (Join-Path $build "CMakeCache.txt")) -and
        -not ((& cmake --help) -join "`n").Contains($generator)) {
        $bundled = Join-Path $ide "CMake\CMake\bin"
        if (-not (Test-Path -LiteralPath (Join-Path $bundled "cmake.exe"))) {
            throw "This CMake ($((Get-Command cmake).Source)) doesn't know $generator. Update CMake, or add 'C++ CMake tools for Windows' in the Visual Studio Installer."
        }
        $env:PATH = "$bundled;$env:PATH"
    }
} elseif (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    throw "CMake isn't installed."
}

if ($Pull) {
    Write-Host "== Getting the latest code" -ForegroundColor Cyan
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { throw "Git isn't installed, so the code can't be updated." }
    # Each reason a pull can't be done, said as it is.
    $said = Invoke-Quietly "git" @("-C", $root, "rev-parse", "--is-inside-work-tree")
    if ($LASTEXITCODE -ne 0 -and $said -match "dubious ownership") {
        throw "Git won't use this folder, because another Windows account owns it. To allow it, run: git config --global --add safe.directory `"$($root.Replace('\', '/'))`""
    }
    if ($LASTEXITCODE -ne 0) { throw "this folder isn't a git clone (a downloaded .zip, say), so it can't update itself: get the project with 'git clone https://github.com/Qilin1066/GBTGhoulies--QilinRecomp', or download the latest again." }
    Invoke-Quietly "git" @("-C", $root, "rev-parse", "--abbrev-ref", "--symbolic-full-name", "@{u}") | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "this clone's branch follows no branch on GitHub, so there's nothing to pull: 'git checkout main' first." }
    $before = & git -C $root rev-parse HEAD
    & git -C $root pull --ff-only
    if ($LASTEXITCODE -ne 0) { throw "git pull failed (exit code $LASTEXITCODE). If you changed files in the project folder, that's why ('git status' lists them)." }
    $after = & git -C $root rev-parse HEAD
    if ($before -ne $after) {
        # This copy of the script was read before the pull: the new one builds the new code.
        $again = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $PSCommandPath)
        if ($Disc) { $again += @("-Disc", $Disc) }
        if ($Run) { $again += "-Run" }
        if ($ChooseDisc) { $again += "-ChooseDisc" }
        & (Get-Process -Id $PID).Path @again
        exit $LASTEXITCODE
    }
}

# The extracted disc: the one given, else the one used last, else ask.
if (-not $Disc -and -not $ChooseDisc) { $Disc = (Read-GameSelection $discFile) }
$Disc = Resolve-DiscFolder $Disc

# The recompiler first, then the lift, then the game from the lifted code.
$configure = @("-S", $root, "-B", $build, "-DQILIN_GEN_DIR=$gen")
if ($onWindows -and -not (Test-Path -LiteralPath (Join-Path $build "CMakeCache.txt"))) {
    if ($generator) { $configure += @("-G", $generator) }
    $configure += @("-A", "x64")
}
if (-not $onWindows) { $configure += "-DCMAKE_BUILD_TYPE=Release" }
New-Item -ItemType Directory -Force -Path $gen | Out-Null
try {
    Invoke-Step "Configuring" "cmake" $configure
} catch {
    throw "$_. The first build downloads SDL and other parts from GitHub: if the messages above speak of a download, check the internet connection, then start this again."
}
Invoke-Step "Building the recompiler" "cmake" @("--build", $build, "--config", "Release", "--target", "qilin", "--parallel")
$qilin = Find-Built "qilin"
if (-not $qilin) { throw "built, but qilin$exe isn't where it should be" }

# That it is the right disc (another game, another release, a changed or
# incomplete one is named as such), before minutes of building from it.
while ($true) {
    Write-Host "== Checking the disc" -ForegroundColor Cyan
    $saved = [Console]::OutputEncoding
    try {
        try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }   # qilin writes UTF-8 (a title in Japanese, say)
        $answer = (& $qilin identify $Disc --json) -join "`n"
        $code = $LASTEXITCODE
    } finally {
        try { [Console]::OutputEncoding = $saved } catch { }
    }
    $message = $answer
    try { $message = ($answer | ConvertFrom-Json).message } catch { }
    if ($code -eq 0) {
        Write-Host $message
        break
    }
    if (-not $onWindows) { throw "${Disc}: $message" }
    Write-Host $message -ForegroundColor Yellow
    $Disc = Resolve-DiscFolder (Select-DiscFolder)
}
$xbe = Join-Path $Disc "default.xbe"
# Remembered as soon as it checks out: a build that fails later (a full
# disk, a compiler problem) doesn't ask for the folder again next time.
Set-Content -LiteralPath $discFile -Value $Disc -Encoding UTF8

Invoke-Step "Recompiling default.xbe into C++" $qilin @("lift", $xbe, "--out", $gen)
# A function that didn't lift would stop the game when it's reached, long
# after the build: said now, with the list.
$failures = Join-Path $gen "failures.txt"
if ((Test-Path -LiteralPath $failures -PathType Leaf) -and (Get-Item -LiteralPath $failures).Length -gt 0) {
    throw "qilin couldn't recompile all of default.xbe (see $failures)"
}
Invoke-Step "Configuring with the recompiled code" "cmake" @("-S", $root, "-B", $build)
if (Get-RunningGame (Find-Built "qilin_run")) {
    throw "Grabbed by the Ghoulies is running, so it can't be rebuilt: close it, then start this again."
}
Invoke-Step "Building Grabbed by the Ghoulies (the first time compiles the whole game: 10 to 40 minutes)" "cmake" @("--build", $build, "--config", "Release", "--target", "qilin_run", "--parallel")
$game = Find-Built "qilin_run"
if (-not $game) { throw "built, but qilin_run$exe isn't where it should be" }

Write-Host "Built: $game" -ForegroundColor Green
if ($Run) {
    Write-Host "Starting Grabbed by the Ghoulies..."
    Start-Game $game $Disc
} else {
    Write-Host "Run it with:  & `"$game`" --game-dir `"$Disc`" `"$xbe`""
}
