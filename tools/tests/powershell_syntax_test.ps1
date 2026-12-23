# Parse our launchers on every machine with PowerShell, without game files.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
foreach ($relative in @("tools/build-ghoulies.ps1")) {
    $tokens = $null
    $parseErrors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile(
        (Join-Path $root $relative), [ref]$tokens, [ref]$parseErrors)
    if ($parseErrors.Count) {
        throw "${relative}: $($parseErrors | Out-String)"
    }
    # A project folder may have [ or ] in its name, which -Path and
    # Start-Process's folder and redirect paths read as wildcards: files are
    # named with -LiteralPath, and Start-Process is given escaped paths, never
    # both redirects at once (Windows PowerShell reads the output's path
    # unescaped then).
    $commands = $ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.CommandAst] }, $true)
    foreach ($command in $commands) {
        $name = $command.GetCommandName()
        $line = $command.Extent.StartLineNumber
        $elements = $command.CommandElements
        if ($name -in @("Set-Content", "Get-Content", "Test-Path", "Add-Content", "Out-File")) {
            $literal = $elements | Where-Object {
                $_ -is [System.Management.Automation.Language.CommandParameterAst] -and $_.ParameterName -eq "LiteralPath" }
            if (-not $literal) { throw "${relative}:${line}: $name without -LiteralPath" }
        }
        if ($name -eq "Start-Process") {
            $redirects = $elements | Where-Object {
                $_ -is [System.Management.Automation.Language.CommandParameterAst] -and
                $_.ParameterName -in @("RedirectStandardOutput", "RedirectStandardError") }
            if (@($redirects).Count -gt 1) { throw "${relative}:${line}: Start-Process with both redirects" }
            for ($k = 0; $k -lt $elements.Count; ++$k) {
                $p = $elements[$k]
                if ($p -isnot [System.Management.Automation.Language.CommandParameterAst]) { continue }
                if ($p.ParameterName -notin @("RedirectStandardOutput", "RedirectStandardError", "RedirectStandardInput", "WorkingDirectory")) { continue }
                $value = if ($p.Argument) { $p.Argument } else { $elements[$k + 1] }
                if ($value.Extent.Text -notmatch '^\(Get-LiteralPattern ') {
                    throw "${relative}:${line}: Start-Process -$($p.ParameterName) $($value.Extent.Text) isn't escaped (Get-LiteralPattern)"
                }
            }
        }
    }
    Write-Host "Parsed $relative"
}

# build-ghoulies.ps1's helpers that need no Visual Studio, game or window,
# taken from the script and run here.
$tokens = $null
$parseErrors = $null
$script = [System.Management.Automation.Language.Parser]::ParseFile(
    (Join-Path $root "tools/build-ghoulies.ps1"), [ref]$tokens, [ref]$parseErrors)
$helpers = @("Quote-GamePath", "Get-VsGenerator", "Test-DiscImage", "Read-GameSelection", "Test-SameFile", "Test-Within", "Get-StaleCacheReason", "Invoke-Quietly", "Resolve-Disc", "Get-FailureHint", "Get-FirstErrors", "Get-PullFailure")
foreach ($name in $helpers) {
    $definition = $script.Find({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $name }, $true)
    if (-not $definition) { throw "build-ghoulies.ps1 has no function $name" }
    . ([scriptblock]::Create($definition.Extent.Text))
}
# What -Clean and an extraction must leave alone: the disc, wherever under the folder it is.
foreach ($case in @(@("a/b/disc.iso", "a/b", $true), @("a/b/", "a/b", $true), @("a/bc/disc.iso", "a/b", $false), @("a", "a/b", $false))) {
    $at = [IO.Path]::GetTempPath()
    if ((Test-Within (Join-Path $at $case[0]) (Join-Path $at $case[1])) -ne $case[2]) { throw "Test-Within $($case[0]) in $($case[1]) isn't $($case[2])" }
}
function Assert-Same($what, $got, $want) {
    if ($got -cne $want) { throw "${what}: got [$got], want [$want]" }
}
# A drive's root keeps its backslash, doubled so the closing quote isn't escaped.
Assert-Same "Quote-GamePath root" (Quote-GamePath 'E:\') '"E:\\"'
Assert-Same "Quote-GamePath folder" (Quote-GamePath 'D:\My Games\Ghoulies [USA]') '"D:\My Games\Ghoulies [USA]"'
# Visual Studio 2026 is built with its own generator, not 2022's.
Assert-Same "Get-VsGenerator 2022" (Get-VsGenerator "2022") "Visual Studio 17 2022"
Assert-Same "Get-VsGenerator 2026" (Get-VsGenerator "2026") "Visual Studio 18 2026"
Assert-Same "Get-VsGenerator unknown" (Get-VsGenerator "2019") ""
# A failed step is told by its cause, and by its first error among other files' progress.
$output = @("  chunk_01.cpp", "D:\g\chunk_07.cpp(12,3): fatal error C1060: compiler is out of heap space [D:\g\qilin_run.vcxproj]", "  chunk_08.cpp", "  0 errors: none")
if (-not (Get-FailureHint ($output -join "`n")).Contains("memory")) { throw "Get-FailureHint: out of memory isn't told" }
if (-not (Get-FailureHint "LINK : fatal error LNK1104: cannot open file 'D:\g\Release\qilin_run.exe'").Contains("in use")) { throw "Get-FailureHint: a file in use isn't told" }
Assert-Same "Get-FailureHint unknown" (Get-FailureHint "chunk.cpp(1): error C2065: undeclared") ""
Assert-Same "Get-FirstErrors" ((Get-FirstErrors $output 5) -join "|") $output[1]
if (-not (Get-PullFailure "fatal: unable to access 'https://github.com/': Could not resolve host: github.com").Contains("internet")) { throw "Get-PullFailure: no connection isn't told" }
if (-not (Get-PullFailure "error: Your local changes to the following files would be overwritten by merge:").Contains("changed")) { throw "Get-PullFailure: changed files aren't told" }
if (-not (Get-PullFailure "fatal: Not possible to fast-forward, aborting.").Contains("commits")) { throw "Get-PullFailure: own commits aren't told" }
$scratch = Join-Path ([IO.Path]::GetTempPath()) ("qilin-ps-test-" + [guid]::NewGuid().ToString("N") + " [1]")
[IO.Directory]::CreateDirectory($scratch) | Out-Null
try {
    # The remembered disc folder, written as UTF-8 without a byte order mark
    # (PowerShell 7's Set-Content), read back whole by Windows PowerShell too.
    $remembered = "C:\Spiele\Gr" + [char]0xFC + "ne Geister [" + [char]0x30B0 + "]"
    $file = Join-Path $scratch "disc-folder.txt"
    [IO.File]::WriteAllText($file, $remembered + "`r`n", (New-Object System.Text.UTF8Encoding($false)))
    Assert-Same "Read-GameSelection" (Read-GameSelection $file) $remembered
    Assert-Same "Read-GameSelection missing" (Read-GameSelection (Join-Path $scratch "none.txt")) ""
    # A disc image is told apart from the extracted folder (any case).
    $image = Join-Path $scratch "Ghoulies [USA].XISO"
    [IO.File]::WriteAllBytes($image, [byte[]]@(0))
    Assert-Same "Test-DiscImage image" (Test-DiscImage $image) $true
    Assert-Same "Test-DiscImage folder" (Test-DiscImage $scratch) $false
    Assert-Same "Test-DiscImage other file" (Test-DiscImage $file) $false
    # default.xbe itself, given for its folder.
    $xbe = Join-Path $scratch "default.xbe"
    [IO.File]::WriteAllBytes($xbe, [byte[]]@(0))
    Assert-Same "Resolve-Disc default.xbe" (Resolve-Disc $xbe) (Resolve-Disc $scratch)
    Assert-Same "Resolve-Disc image" (Resolve-Disc $image) $image
    # A build folder CMake would refuse: moved, or its Visual Studio gone.
    $cache = Join-Path $scratch "CMakeCache.txt"
    Assert-Same "Get-StaleCacheReason none" (Get-StaleCacheReason $scratch "C:\Ghoulies") ""
    $here = $scratch.Replace("\", "/")
    [IO.File]::WriteAllText($cache, "CMAKE_CACHEFILE_DIR:INTERNAL=$here`nCMAKE_HOME_DIRECTORY:INTERNAL=C:/Ghoulies`nCMAKE_GENERATOR_INSTANCE:INTERNAL=$here`n")
    Assert-Same "Get-StaleCacheReason same" (Get-StaleCacheReason $scratch "C:\Ghoulies") ""
    if (-not (Get-StaleCacheReason $scratch "D:\Ghoulies").Contains("moved")) { throw "Get-StaleCacheReason: a moved project isn't told" }
    [IO.File]::WriteAllText($cache, "CMAKE_HOME_DIRECTORY:INTERNAL=C:/Ghoulies`nCMAKE_GENERATOR_INSTANCE:INTERNAL=$here/gone`n")
    if (-not (Get-StaleCacheReason $scratch "C:\Ghoulies").Contains("gone")) { throw "Get-StaleCacheReason: a removed Visual Studio isn't told" }
    # A program that fails with a message ends neither the script nor silently.
    $said = Invoke-Quietly (Get-Process -Id $PID).Path @("-NoProfile", "-Command", "[Console]::Error.WriteLine('fatal: said so'); exit 3")
    Assert-Same "Invoke-Quietly exit code" $LASTEXITCODE 3
    if (-not $said.Contains("fatal: said so")) { throw "Invoke-Quietly: got [$said]" }
} finally {
    [IO.Directory]::Delete($scratch, $true)
}
Write-Host "build-ghoulies.ps1's helpers pass"
