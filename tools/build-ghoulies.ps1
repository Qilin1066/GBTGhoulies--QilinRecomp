# Builds the game in one go from the source, as the build scripts of
# ApbArcade--QilinRecomp and PunchOutWii--QilinRecomp do: the recompiler, the lift of your disc's
# default.xbe, then the game. Run it again after a `git pull`: only what
# changed is rebuilt (the lift leaves unchanged files alone).
#
#   powershell -ExecutionPolicy Bypass -File tools\build-ghoulies.ps1 [-Disc <folder>] [-Run] [-Pull] [-ChooseDisc] [-Play]
#
# On Windows, "Play Ghoulies.bat" and "Update Ghoulies.bat" in the project's
# folder run it for you: double-click them. It needs Visual Studio 2022
# 17.10 or newer (with "Desktop development with C++") and finds its CMake
# and Git itself, from any window. With no -Disc it uses the folder it used
# last (build-game\disc-folder.txt), else asks with a folder picker: the
# extracted disc, the folder holding default.xbe. -Run starts the game after;
# -Pull fetches the latest code first; -Play starts it straight away if it's
# already built. The game's messages go to build-game\run.log.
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

function Read-GameSelection([string]$path) {
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        return ([string](Get-Content -LiteralPath $path -Raw)).Trim()
    }
    return ""
}

# Start-Process joins ArgumentList into one command line. Escape backslashes
# before the closing quote so a directory root is passed intact.
function Quote-GamePath([string]$path) {
    '"' + [regex]::Replace($path, '(\\+)$', '$1$1') + '"'
}

$log = Join-Path $build "run.log"
$onWindows = ($PSVersionTable.PSEdition -eq "Desktop") -or $IsWindows   # Windows PowerShell 5.1 has no $IsWindows
$exe = if ($onWindows) { ".exe" } else { "" }

function Find-Built([string]$name) {
    @((Join-Path $build "Release/$name$exe"), (Join-Path $build "$name$exe")) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}

# Start-Process reads its folder and redirect paths as wildcards, so a
# project folder with [ or ] in its name matches nothing there: paths are
# given escaped, and a log file must exist first for its escaped name to
# resolve. Windows PowerShell also reads the output's path unescaped when
# the errors are redirected too, so on Windows cmd.exe redirects both.
function Get-LiteralPattern([string]$path) { [Management.Automation.WildcardPattern]::Escape($path) }

function Start-Game([string]$game, [string]$disc) {
    $xbe = Join-Path $disc "default.xbe"
    $arguments = @((Quote-GamePath $game), "--game-dir", (Quote-GamePath $disc), (Quote-GamePath $xbe)) -join " "
    if ($onWindows) {
        $errors = Join-Path $build "run-errors.log"
        Start-Process -FilePath $env:ComSpec -ArgumentList "/d /s /c `"$arguments >`"$log`" 2>`"$errors`"`"" `
            -WorkingDirectory (Get-LiteralPattern (Split-Path -Parent $game)) -WindowStyle Hidden
    } else {
        Set-Content -LiteralPath $log -Value $null
        Start-Process -FilePath $game -ArgumentList @("--game-dir", (Quote-GamePath $disc), (Quote-GamePath $xbe)) `
            -RedirectStandardOutput (Get-LiteralPattern $log)
    }
    Write-Host "The game's messages go to $log"
}

if ($Play -and -not $Disc -and -not $ChooseDisc -and -not $Pull) {
    $built = Find-Built "qilin_run"
    if ($built -and (Test-Path -LiteralPath $discFile -PathType Leaf)) {
        $last = Read-GameSelection $discFile
        if (-not $last -or -not (Test-Path -LiteralPath (Join-Path $last "default.xbe") -PathType Leaf)) {
            throw "The remembered disc is incomplete or moved. Use -ChooseDisc to select it again."
        }
        Start-Game $built $last
        exit 0
    }
    Write-Host "Grabbed by the Ghoulies isn't built yet: building it now. The first build takes 10 to 40 minutes."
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
if ($onWindows) {
    $vs = ""
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path -LiteralPath $vswhere) { $vs = & $vswhere -latest -products * -property installationPath | Select-Object -First 1 }
    $ide = if ($vs) { Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft" } else { "" }
    $haveCmake = Add-Tool "cmake" @($(if ($ide) { Join-Path $ide "CMake\CMake\bin" }), (Join-Path $env:ProgramFiles "CMake\bin"))
    $haveGit = Add-Tool "git" @((Join-Path $env:ProgramFiles "Git\cmd"), $(if ($ide) { Join-Path $ide "TeamFoundation\Team Explorer\Git\cmd" }))
    if (-not $vs) { throw "Visual Studio 2022 wasn't found. Install it (the free Community edition) with 'Desktop development with C++'." }
    if (-not $haveCmake) { throw "CMake wasn't found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'." }
    if (-not $haveGit) { throw "Git wasn't found. Install Git for Windows (git-scm.com), or add 'Git for Windows' in the Visual Studio Installer." }
} elseif (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    throw "CMake isn't installed."
}

if ($Pull) {
    Write-Host "== Getting the latest code" -ForegroundColor Cyan
    & git -C $root pull --ff-only
    if ($LASTEXITCODE -ne 0) { throw "git pull failed (exit code $LASTEXITCODE). If you changed files in the project folder, that's why." }
}

# The extracted disc: the one used last, else ask.
if (-not $Disc -and -not $ChooseDisc) { $Disc = (Read-GameSelection $discFile) }
while (-not $Disc -or -not (Test-Path -LiteralPath (Join-Path $Disc "default.xbe") -PathType Leaf)) {
    if ($Disc) { Write-Host "$Disc has no default.xbe: choose the extracted disc's folder (it holds default.xbe, bundles, xwavebank and the rest)." -ForegroundColor Yellow }
    if (-not $onWindows) { throw "give the extracted disc with -Disc <folder>" }
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = "Choose your extracted Grabbed by the Ghoulies disc: the folder that holds default.xbe"
    $dialog.ShowNewFolderButton = $false
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { throw "no disc folder chosen" }
    $Disc = $dialog.SelectedPath
}
$Disc = (Resolve-Path -LiteralPath $Disc).ProviderPath
$xbe = Join-Path $Disc "default.xbe"

# The recompiler first, then the lift, then the game from the lifted code.
$configure = @("-S", $root, "-B", $build, "-DQILIN_GEN_DIR=$gen")
if ($onWindows -and -not (Test-Path -LiteralPath (Join-Path $build "CMakeCache.txt"))) { $configure += @("-G", "Visual Studio 17 2022", "-A", "x64") }
if (-not $onWindows) { $configure += "-DCMAKE_BUILD_TYPE=Release" }
New-Item -ItemType Directory -Force -Path $gen | Out-Null
Invoke-Step "Configuring" "cmake" $configure
Invoke-Step "Building the recompiler" "cmake" @("--build", $build, "--config", "Release", "--target", "qilin", "--parallel")
$qilin = Find-Built "qilin"
if (-not $qilin) { throw "built, but qilin$exe isn't where it should be" }
Invoke-Step "Recompiling default.xbe into C++" $qilin @("lift", $xbe, "--out", $gen)
Invoke-Step "Configuring with the recompiled code" "cmake" @("-S", $root, "-B", $build)
Invoke-Step "Building Grabbed by the Ghoulies (the first time compiles the whole game: 10 to 40 minutes)" "cmake" @("--build", $build, "--config", "Release", "--target", "qilin_run", "--parallel")
$game = Find-Built "qilin_run"
if (-not $game) { throw "built, but qilin_run$exe isn't where it should be" }

Set-Content -LiteralPath $discFile -Value $Disc -Encoding UTF8
Write-Host "Built: $game" -ForegroundColor Green
if ($Run) {
    Write-Host "Starting Grabbed by the Ghoulies..."
    Start-Game $game $Disc
} else {
    Write-Host "Run it with:  & `"$game`" --game-dir `"$Disc`" `"$xbe`""
}
