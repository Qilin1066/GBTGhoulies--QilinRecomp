# Builds the game in one go from the source, as the build scripts of
# ApbArcade--QilinRecomp and PunchOutWii--QilinRecomp do: the recompiler, the lift of your disc's
# default.xbe, then the game. Run it again after a `git pull`: only what
# changed is rebuilt (the lift leaves unchanged files alone).
#
#   powershell -ExecutionPolicy Bypass -File tools\build-ghoulies.ps1 [-Disc <image or folder>] [-Run] [-Pull] [-ChooseDisc] [-Play] [-Clean]
#
# On Windows, "Play Ghoulies.bat" and "Update Ghoulies.bat" in the project's
# folder run it for you: double-click them. It needs Visual Studio 2022
# 17.10 or newer, or Visual Studio 2026 (with "Desktop development with
# C++"), and finds its CMake and Git itself, from any window. With no -Disc
# it uses the folder it used last (build-game\disc-folder.txt), else asks
# with a file picker: a disc image (.iso, .xiso), extracted to
# build-game\disc, or the default.xbe of an extracted disc; checked with
# `qilin identify` before it is lifted. -Run starts the game after; -Pull
# fetches the latest code first; -Play starts it straight away if it's
# already built; -Clean throws away what was built (the disc stays) and
# builds it anew. The build's messages are also in build-game\build.log, the
# game's in build-game\run.log and build-game\run-errors.log.
param(
    [string]$Disc = "",
    [switch]$Run,
    [switch]$Pull,
    [switch]$ChooseDisc,
    [switch]$Play,
    [switch]$Clean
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

# What a failed step's output says went wrong, in words that say what to do;
# nothing for a failure not known here.
function Get-FailureHint([string]$text) {
    if ($text -match 'fatal error C1060|fatal error C1002|fatal error C1076|LNK1102|bad allocation|error C3859') {
        return "The compiler ran out of memory. Close other programs (browsers above all) and start this again: it goes on from the files already compiled."
    }
    if ($text -match 'No space left on device|not enough space on the disk|LNK1180|not enough free space') {
        return "The disk is full. Free some space on it and start this again: it goes on from the files already compiled."
    }
    if ($text -match 'Could not resolve host|Couldn''t resolve host|Failed to connect|Timeout was reached|SSL connect error') {
        return "A download failed. Check the internet connection, then start this again."
    }
    if ($text -match 'LNK1168|LNK1104: cannot open file ''[^'']*qilin_run\.exe') {
        return "The game's program file is in use: close the game (and wait for an antivirus scan of it to end), then start this again."
    }
    if ($text -match 'fatal error C1001') {
        return "The compiler itself failed. Update Visual Studio in the Visual Studio Installer, then start this again."
    }
    return ""
}

# The first lines of a failed step's output that name an error: the end of a
# build that compiles files side by side is mostly other files' progress.
function Get-FirstErrors([string[]]$lines, [int]$most) {
    @($lines | Where-Object { $_ -match '(^|[\s:])(fatal )?error( [A-Z]+[0-9]+)?\s*:|CMake Error' } | Select-Object -Unique -First $most)
}

# Why `git pull --ff-only` failed, from what it said.
function Get-PullFailure([string]$said) {
    if ($said -match 'Could not resolve host|unable to access|Failed to connect|Connection (was|timed)|early EOF') {
        return "GitHub can't be reached: check the internet connection, then start this again. (Play Ghoulies.bat starts the game you have.)"
    }
    if ($said -match 'would be overwritten by merge|local changes') {
        return "files in the project folder were changed, and the update changes them too. 'git stash' in the project folder puts your changes aside ('git stash pop' brings them back)."
    }
    if ($said -match 'Not possible to fast-forward|[Dd]iverg') {
        return "this copy has commits of its own that GitHub's doesn't: 'git pull --rebase' puts them on top of the latest."
    }
    if ($said -match 'index\.lock') {
        return "another git is at work in this folder (or one that crashed left .git\index.lock behind: delete that file if none is)."
    }
    return "git pull failed: the message above says why."
}

# Runs a program for its exit code ($LASTEXITCODE) and returns what it said.
# Windows PowerShell makes an error of each line written to a redirected
# error stream, which "Stop" would end the script with.
function Invoke-Quietly([string]$program, [string[]]$arguments) {
    $ErrorActionPreference = "Continue"
    return ((& $program @arguments 2>&1 | ForEach-Object { "$_" }) -join "`n").Trim()
}

$buildLog = Join-Path $build "build.log"
$log = Join-Path $build "run.log"
$errors = Join-Path $build "run-errors.log"
$onWindows = ($PSVersionTable.PSEdition -eq "Desktop") -or $IsWindows   # Windows PowerShell 5.1 has no $IsWindows
# After --parallel: nothing for Visual Studio, which takes the processor's
# threads; make, without a number, would start every file at once.
$atOnce = @(if (-not $onWindows) { "$([Environment]::ProcessorCount)" })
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
    foreach ($old in @($log, $errors)) {   # the run before's, for a report made after starting it again
        if (Test-Path -LiteralPath $old -PathType Leaf) { Move-Item -LiteralPath $old -Destination "$old.previous" -Force }
    }
    $arguments = @((Quote-GamePath $game), "--game-dir", (Quote-GamePath $disc), (Quote-GamePath $xbe)) -join " "
    if ($onWindows) {
        $started = Start-Process -PassThru -FilePath $env:ComSpec -ArgumentList "/d /s /c `"$arguments >`"$log`" 2>`"$errors`"`"" `
            -WorkingDirectory (Get-LiteralPattern (Split-Path -Parent $game)) -WindowStyle Hidden
        Write-Host "The game's messages go to $log and $errors"
    } else {
        Set-Content -LiteralPath $log -Value $null
        $started = Start-Process -PassThru -FilePath $game -ArgumentList @("--game-dir", (Quote-GamePath $disc), (Quote-GamePath $xbe)) `
            -RedirectStandardOutput (Get-LiteralPattern $log)
        Write-Host "The game's messages go to $log"
    }
    # One that ends at once (no Vulkan 1.3 driver, say) would only have
    # flashed past: its last words are shown here.
    $null = $started.Handle   # (without it Windows PowerShell has no ExitCode)
    if ($started.WaitForExit(4000) -and $started.ExitCode -ne 0) {
        foreach ($file in @($errors, $log)) {
            if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { continue }
            $last = @(Get-Content -LiteralPath $file -Tail 12 -Encoding UTF8)
            if ($last.Count) { Write-Host ($last -join "`n") -ForegroundColor Yellow; break }
        }
        throw "the game ended as soon as it started (exit code $($started.ExitCode)). Its last messages are above."
    }
}

# The disc image, or the extracted disc by its default.xbe, from a file
# picker (Windows; elsewhere -Disc says it).
function Select-Disc {
    if (-not $onWindows) { throw "give your disc image or the extracted disc with -Disc <image or folder>" }
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.OpenFileDialog
    $dialog.Title = "Choose your Grabbed by the Ghoulies disc image, or default.xbe in the extracted disc"
    $dialog.Filter = "Xbox disc (*.iso, *.xiso, default.xbe)|*.iso;*.xiso;default.xbe|Any file|*.*"   # (another kind is named, with what to do)
    $owner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true }   # else the dialog can open behind the console
    try { $answer = $dialog.ShowDialog($owner) } finally { $owner.Dispose(); $dialog.Dispose() }
    if ($answer -ne [System.Windows.Forms.DialogResult]::OK) { throw "no disc chosen" }
    return $dialog.FileName
}

# Until it is a disc image or a folder holding default.xbe: says what's
# wrong with the one given, then asks for another.
function Resolve-Disc([string]$disc) {
    while ($true) {
        if ($disc -and (Test-DiscImage $disc)) { return (Resolve-Path -LiteralPath $disc).ProviderPath }
        # default.xbe itself, given for its folder.
        if ($disc -and [IO.Path]::GetFileName($disc) -eq "default.xbe" -and (Test-Path -LiteralPath $disc -PathType Leaf)) {
            $disc = [IO.Path]::GetDirectoryName((Resolve-Path -LiteralPath $disc).ProviderPath)
        }
        if ($disc -and (Test-Path -LiteralPath (Join-Path $disc "default.xbe") -PathType Leaf)) { break }
        if ($disc) {
            Write-Host "$disc is neither a disc image (.iso, .xiso) nor an extracted disc's folder (it holds default.xbe, bundles, xwavebank and the rest)." -ForegroundColor Yellow
        }
        $disc = Select-Disc
    }
    # A whole path, without a separator at the end (a drive's root keeps it).
    $disc = (Resolve-Path -LiteralPath $disc).ProviderPath
    if ($disc.Length -gt 3) { $disc = $disc.TrimEnd('\', '/') }
    return $disc
}

# Whether a path is a folder (or file), or in it.
function Test-Within([string]$path, [string]$folder) {
    $inner = [IO.Path]::GetFullPath($path).TrimEnd('\', '/')
    $outer = [IO.Path]::GetFullPath($folder).TrimEnd('\', '/')
    return $inner -eq $outer -or $inner.StartsWith($outer + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
}

if ($Play -and -not $Clean -and -not $Disc -and -not $ChooseDisc -and -not $Pull) {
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
        Write-Host "Choose your disc image, or default.xbe in the extracted disc." -ForegroundColor Yellow
    } else {
        Write-Host "Grabbed by the Ghoulies isn't built yet: building it now. The first build takes 10 to 40 minutes."
    }
}
if ($Play) { $Run = $true }

# Runs a step of the build, its messages on the screen and in build.log. A
# failure is told by its first errors and what to do about it, where known.
function Invoke-Step([string]$what, [string]$program, [string[]]$arguments) {
    Write-Host "== $what" -ForegroundColor Cyan
    $lines = New-Object System.Collections.Generic.List[string]
    $writer = New-Object System.IO.StreamWriter($buildLog, $true, (New-Object System.Text.UTF8Encoding($false)))
    try {
        $writer.WriteLine("== $what")
        $ErrorActionPreference = "Continue"   # as in Invoke-Quietly
        & $program @arguments 2>&1 | ForEach-Object { Write-Host "$_"; $writer.WriteLine("$_"); $lines.Add("$_") }
        $code = $LASTEXITCODE
    } finally {
        $writer.Dispose()
        $ErrorActionPreference = "Stop"
    }
    if ($code -eq 0) { return }
    $first = Get-FirstErrors $lines 5
    if ($first) { Write-Host ("`nThe first errors:`n" + ($first -join "`n")) -ForegroundColor Red }
    $hint = Get-FailureHint ($lines -join "`n")
    throw ("$what failed (exit code $code). " + "$hint All its messages are in $buildLog".TrimStart())
}

# Keeps Windows from going to sleep in the middle of a build; the screen may
# still go dark. Ends with this script.
function Disable-Sleep {
    if (-not $onWindows) { return }
    try {
        $power = Add-Type -PassThru -Name Power -Namespace Qilin -MemberDefinition `
            '[System.Runtime.InteropServices.DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint state);'
        $null = $power::SetThreadExecutionState([uint32]2147483649)   # ES_CONTINUOUS | ES_SYSTEM_REQUIRED
    } catch { }   # a machine that forbids it builds all the same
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
    if (-not $vs) { throw "Visual Studio 2022 (17.10 or newer) or 2026 wasn't found. Install the free Community edition with 'Desktop development with C++' (about 10 GB). This command does it, in a new window of this kind; then start this again:`n`n  winget install Microsoft.VisualStudio.2022.Community --override `"--wait --passive --add Microsoft.VisualStudio.Workload.NativeDesktop --includeRecommended`"" }
    if (-not $haveCmake) { throw "CMake wasn't found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'." }
    if ($Pull -and -not $haveGit) { throw "Git wasn't found. Install Git for Windows ('winget install Git.Git', or git-scm.com), or add 'Git for Windows' in the Visual Studio Installer." }
    $generator = Get-VsGenerator $vsLine
    # An older CMake on the PATH may not know the newest Visual Studio: its own CMake does.
    if ($generator -and ($Clean -or -not (Test-Path -LiteralPath (Join-Path $build "CMakeCache.txt"))) -and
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
    $said = Invoke-Quietly "git" @("-C", $root, "pull", "--ff-only")
    $code = $LASTEXITCODE
    if ($said) { Write-Host $said }
    if ($code -ne 0) { throw (Get-PullFailure $said) }
    $after = & git -C $root rev-parse HEAD
    if ($before -ne $after) {
        Write-Host "New since your last update (CHANGELOG.md has the details):" -ForegroundColor Green
        & git -C $root --no-pager log --no-merges --format="  %s" -n 12 "$before..$after"
        # This copy of the script was read before the pull: the new one builds the new code.
        $again = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $PSCommandPath)
        if ($Disc) { $again += @("-Disc", $Disc) }
        if ($Run) { $again += "-Run" }
        if ($ChooseDisc) { $again += "-ChooseDisc" }
        if ($Clean) { $again += "-Clean" }
        & (Get-Process -Id $PID).Path @again
        exit $LASTEXITCODE
    }
}

# The disc: the one given, else the one used last, else ask.
if (-not $Disc -and -not $ChooseDisc) { $Disc = (Read-GameSelection $discFile) }
$Disc = Resolve-Disc $Disc
# Only now, with the tools, the new code and the disc there: before, a build
# that couldn't begin left no game at all. A disc kept somewhere in the
# build's folder stays, wherever it is.
if ($Clean -and (Test-Path -LiteralPath $build)) {
    if (Get-RunningGame (Find-Built "qilin_run")) { throw "Grabbed by the Ghoulies is running: close it, then start this again." }
    Write-Host "Throwing away what was built (your disc and saves stay)." -ForegroundColor Yellow
    $discs = @($Disc, (Read-GameSelection $discFile)) | Where-Object { $_ }
    Get-ChildItem -LiteralPath $build -Force | Where-Object { $_.Name -notin @("disc", "disc-folder.txt") } | ForEach-Object {
        $item = $_.FullName
        if (-not ($discs | Where-Object { Test-Within $_ $item })) { Remove-Item -LiteralPath $item -Recurse -Force }
    }
}

# Said now rather than after half an hour. (The deepest file a build makes is
# about 130 characters below the project's folder; Windows' limit is 260.)
if ($onWindows -and $root.Length -gt 120) {
    Write-Host "The project's folder has a long path ($($root.Length) characters): if the build stops at a file it can't find or open, move the project somewhere shorter, such as C:\Games." -ForegroundColor Yellow
}
if (-not (Find-Built "qilin_run")) {
    $free = [long]::MaxValue
    try { $free = (New-Object System.IO.DriveInfo([IO.Path]::GetPathRoot($root))).AvailableFreeSpace } catch { }   # a network share has no drive to ask
    if ($onWindows -and $free -lt 4GB) {
        Write-Host ("Only {0:N1} GB are free on this drive: a first build needs a few. If it stops for lack of space, free some and start it again." -f ($free / 1GB)) -ForegroundColor Yellow
    }
}
Disable-Sleep
$began = Get-Date

# The recompiler first, then the lift, then the game from the lifted code.
$configure = @("-S", $root, "-B", $build, "-DQILIN_GEN_DIR=$gen")
if ($onWindows -and -not (Test-Path -LiteralPath (Join-Path $build "CMakeCache.txt"))) {
    if ($generator) { $configure += @("-G", $generator) }
    $configure += @("-A", "x64")
}
if (-not $onWindows) { $configure += "-DCMAKE_BUILD_TYPE=Release" }
New-Item -ItemType Directory -Force -Path $gen | Out-Null
Set-Content -LiteralPath $buildLog -Value "$(Get-Date -Format s)" -Encoding UTF8
try {
    Invoke-Step "Configuring" "cmake" $configure
} catch {
    throw "$_. The first build downloads SDL and other parts from GitHub: if the messages above speak of a download, check the internet connection, then start this again."
}
Invoke-Step "Building the recompiler" "cmake" (@("--build", $build, "--config", "Release", "--target", "qilin", "--parallel") + $atOnce)
$qilin = Find-Built "qilin"
if (-not $qilin) { throw "built, but qilin$exe isn't where it should be" }

# A disc image, extracted once into build-game\disc: into a folder beside it
# first, so that one stopped half way isn't taken for the disc.
function Expand-Disc([string]$image) {
    $folder = Join-Path $build "disc"
    $partial = Join-Path $build "disc.partial"
    if ((Test-Within $image $folder) -or (Test-Within $image $partial)) {
        throw "$image is in a folder this replaces with the extracted disc, which would delete it: move it somewhere else, then start this again."
    }
    if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Recurse -Force }
    Invoke-Step "Extracting the disc image (once; about 3 GB)" $qilin @("extract", $image, "--out", $partial)
    if (Test-Path -LiteralPath $folder) { Remove-Item -LiteralPath $folder -Recurse -Force }
    Move-Item -LiteralPath $partial -Destination $folder
    return $folder
}

# That it is the right disc (another game, another release, a changed or
# incomplete one is named as such), before minutes of building from it.
while ($true) {
    Write-Host "== Checking the disc" -ForegroundColor Cyan
    $saved = [Console]::OutputEncoding
    try {
        try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }   # qilin writes UTF-8 (a title in Japanese, say)
        $answer = (& $qilin identify $Disc --json --allow-disc-image) -join "`n"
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
    $Disc = Resolve-Disc (Select-Disc)
}
if (Test-DiscImage $Disc) {
    if (Get-RunningGame (Find-Built "qilin_run")) { throw "Grabbed by the Ghoulies is running: close it, then start this again." }
    $Disc = Expand-Disc $Disc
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
# Behind whatever else the computer is doing meanwhile. (The game is started
# at the usual priority again: it takes on this script's.)
$self = Get-Process -Id $PID
$usual = $self.PriorityClass
try {
    if ($onWindows) { $self.PriorityClass = "BelowNormal" }
    Invoke-Step "Building Grabbed by the Ghoulies (the first time compiles the whole game: 10 to 40 minutes)" "cmake" (@("--build", $build, "--config", "Release", "--target", "qilin_run", "--parallel") + $atOnce)
} finally {
    if ($onWindows) { $self.PriorityClass = $usual }
}
$game = Find-Built "qilin_run"
if (-not $game) { throw "built, but qilin_run$exe isn't where it should be" }

Write-Host ("Built in {0:N0} min: {1}" -f [Math]::Ceiling(((Get-Date) - $began).TotalMinutes), $game) -ForegroundColor Green
if ($Run) {
    Write-Host "Starting Grabbed by the Ghoulies..."
    Start-Game $game $Disc
} else {
    Write-Host "Run it with:  & `"$game`" --game-dir `"$Disc`" `"$xbe`""
}
