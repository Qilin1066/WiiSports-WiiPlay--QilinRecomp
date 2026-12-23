# Builds one of the games in one go from the source, as the APB recomp's
# build-apb.ps1: configures (the first time), lifts your disc's main.dol and
# builds the game's program. Run it again after a `git pull`: only what changed
# is rebuilt.
#
#   powershell -ExecutionPolicy Bypass -File tools\build-rp.ps1 -Game <wiisports|wiiplay|wiisportsresort> [-Disc <folder>] [-Run] [-Pull] [-ChooseDisc]
#   powershell -ExecutionPolicy Bypass -File tools\build-rp.ps1 -All [-Pull]
#
# On Windows, "Play Wii Sports.bat", "Play Wii Play.bat", "Play Wii Sports
# Resort.bat" and "Update.bat" in the project's folder run it for you:
# double-click them. It needs Visual Studio 2022 17.10 or newer (with "Desktop
# development with C++") and finds its CMake and Git itself, from any window.
# Each game remembers its own disc (build-game\disc-<game>.txt); with no -Disc
# it uses that, else asks with a folder picker. -Run starts the game after;
# -Pull fetches the latest code first; -Play starts it straight away if it's
# already built. -All rebuilds every game whose disc is remembered, without
# starting any (Update.bat).
param(
    [ValidateSet("wiisports", "wiiplay", "wiisportsresort")]
    [string]$Game = "wiiplay",
    [string]$Disc = "",
    [switch]$Run,
    [switch]$Pull,
    [switch]$ChooseDisc,
    [switch]$Play,     # start the game if it's built (the Play .bat files); else build it, then start it
    [switch]$All       # rebuild every game whose disc is remembered (Update.bat)
)
$ErrorActionPreference = "Stop"
trap {   # any failure: say what in one red line, and end with an error code
    Write-Host ""
    Write-Host "Stopped: $_" -ForegroundColor Red
    exit 1
}
# A drive's root dropped on a Play .bat ("E:\") arrives as E:" (the batch file's %* and the quote after a
# backslash): its stray quote taken off, and a bare drive given its root again.
if ($Disc) {
    $Disc = $Disc.Trim().TrimEnd('"')
    if ($Disc -match '^[A-Za-z]:$') { $Disc += '\' }
}
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build-game"
$onWindows = ($PSVersionTable.PSEdition -eq "Desktop") -or $IsWindows   # Windows PowerShell 5.1 has no $IsWindows

# The games: title, disc ID, the CMake variable naming its main.dol.
$games = [ordered]@{
    "wiisports"       = @{ Title = "Wii Sports"; Id = "RSPE01"; Variable = "QILIN_SPORTS_DOL" }
    "wiiplay"         = @{ Title = "Wii Play"; Id = "RHAE01"; Variable = "QILIN_PLAY_DOL" }
    "wiisportsresort" = @{ Title = "Wii Sports Resort"; Id = "RZTE01"; Variable = "QILIN_RESORT_DOL" }
}
function Get-DiscFile([string]$name) { Join-Path $build "disc-$name.txt" }
# Paths are literal throughout (-LiteralPath): a folder named "Wii Sports [RSPE01]" is a wildcard
# pattern to plain Test-Path and Get-Content, which then never found the disc in it.
function Test-Disc([string]$folder) {
    $folder -and (Test-Path -LiteralPath (Join-Path $folder "sys/main.dol") -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $folder "sys/fst.bin") -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $folder "sys/boot.bin") -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $folder "files") -PathType Container)
}
# The disc's ID, boot.bin's first six bytes ("RSPE01"): another game's or region's disc is found before
# a build of up to 40 minutes, not when the game starts after it.
function Get-DiscId([string]$folder) {
    $path = (Resolve-Path -LiteralPath (Join-Path $folder "sys/boot.bin")).ProviderPath
    $bytes = New-Object byte[] 6
    $stream = [System.IO.File]::OpenRead($path)
    try { $count = $stream.Read($bytes, 0, 6) } finally { $stream.Dispose() }
    -join ([System.Text.Encoding]::ASCII.GetString($bytes, 0, $count).ToCharArray() | Where-Object { $_ -cmatch '[A-Z0-9]' })
}
# The library plan of another region's or revision's disc: data/<ID>/plan.tsv or data/<ID>_<revision>/plan.tsv
# (CMakeLists.txt's rp_game), else nothing.
function Get-DiscPlan([string]$folder, [string]$discId) {
    $path = (Resolve-Path -LiteralPath (Join-Path $folder "sys/boot.bin")).ProviderPath
    $bytes = New-Object byte[] 8
    $stream = [System.IO.File]::OpenRead($path)
    try { $count = $stream.Read($bytes, 0, 8) } finally { $stream.Dispose() }
    $candidates = @((Join-Path $root "data\$discId\plan.tsv"))
    if ($count -ge 8) { $candidates += (Join-Path $root ("data\{0}_{1:D2}\plan.tsv" -f $discId, $bytes[7])) }
    $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
# One argument for Start-Process's command line, quoted, with the backslashes that end it doubled:
# else the closing quote reads as an escaped one, and a disc at a drive's root, E:\, arrived as E:".
function Format-Argument([string]$value) {
    '"' + ($value -replace '(\\+)$', '$1$1') + '"'
}
$exeSuffix = if ($onWindows) { ".exe" } else { "" }
function Find-Program([string]$name) {
    @((Join-Path $build "Release/$name$exeSuffix"), (Join-Path $build "$name$exeSuffix")) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
# The bytes free on the drive holding a folder, or -1 where that can't be told.
function Get-FreeBytes([string]$folder) {
    try {
        $full = [System.IO.Path]::GetFullPath($folder)
        return [int64](New-Object System.IO.DriveInfo ([System.IO.Path]::GetPathRoot($full))).AvailableFreeSpace
    } catch { return [int64]-1 }
}
# The running copy of a program (the game being played), or nothing: Windows doesn't let a running
# program be replaced, so its build failed at its very end, with the linker's "cannot open file" (LNK1104).
function Get-RunningProgram([string]$program) {
    if (-not $program) { return $null }
    $full = [System.IO.Path]::GetFullPath($program)
    @(Get-Process -Name ([System.IO.Path]::GetFileNameWithoutExtension($full)) -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -and [string]::Equals($_.Path, $full, [System.StringComparison]::OrdinalIgnoreCase) }) | Select-Object -First 1
}
# Whether the disc's ID is one this game is built from: its own, or another region's or revision's with a
# library plan of its own (Get-DiscPlan).
function Test-DiscFor([string]$folder, [string]$found, [string]$id) {
    ($found -eq $id) -or ($found.Length -ge 3 -and $found.Substring(0, 3) -eq $id.Substring(0, 3) -and [bool](Get-DiscPlan $folder $found))
}

$title = $games[$Game].Title
$discFile = Get-DiscFile $Game
if ($Play -and -not $All -and -not $Disc -and -not $ChooseDisc -and -not $Pull) {
    $built = Find-Program $Game
    if ($built -and (Test-Path -LiteralPath $discFile -PathType Leaf)) {
        $last = ([string](Get-Content -LiteralPath $discFile -Raw)).Trim()
        if (Test-Disc $last) {
            # A build running in another window (Update.bat, another Play) may be relinking this very
            # program: it was started half-written, or the build then failed on the program in use.
            try { ([IO.File]::Open((Join-Path $build ".build-lock"), 'OpenOrCreate', 'ReadWrite', 'None')).Dispose() }
            catch { throw "a build is running in another window (Update or another Play): let it finish, then start $title again" }
            Start-Process -FilePath $built -ArgumentList (Format-Argument $last) -WorkingDirectory (Split-Path -Parent $built)
            exit 0
        }
        # The disc was moved or deleted: ask for it again (below) rather than stop with "use
        # -ChooseDisc", which a double-clicked Play .bat can't give; only what changed is rebuilt.
        Write-Host "The disc $title was built from ($last) is incomplete or has moved: choose it again." -ForegroundColor Yellow
        $ChooseDisc = $true
    } else {
        Write-Host "$title isn't built yet: building it now. The first build takes 10 to 40 minutes."
    }
    $Run = $true
}

if ($Play) { $Run = $true }

function Invoke-Step([string]$what, [string]$exe, [string[]]$arguments, [int[]]$Codes = @(0)) {
    Write-Host "== $what" -ForegroundColor Cyan
    & $exe @arguments
    if ($Codes -notcontains $LASTEXITCODE) { throw "$what failed (exit code $LASTEXITCODE)" }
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
# The Visual Studios with the C++ tools, 17.10 or newer, newest first (Build Tools alone, or an install
# without C++, isn't enough). -Prerelease: Preview and Insiders installs too.
function Get-VisualStudios([string]$vswhere, [switch]$Prerelease) {
    $query = @("-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-version", "[17.10,", "-format", "json")
    if ($Prerelease) { $query += "-prerelease" }
    $json = (& $vswhere @query) -join "`n"
    if (-not $json) { return @() }
    @(@($json | ConvertFrom-Json) | Where-Object { $_.installationPath } | Sort-Object { [version]$_.installationVersion } -Descending)
}
# The name of Visual Studio <major>'s generator as this CMake knows it ("Visual Studio 18 2026"), or ""
# when it doesn't know it: an older CMake on the PATH (a standalone one, Python's, Strawberry Perl's)
# knows no Visual Studio 2026, and the configure stopped with "Could not create named generator".
function Get-VsGenerator([string]$cmake, [int]$major) {
    $was = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try { $text = (& $cmake -E capabilities 2>$null) -join "`n" } catch { $text = "" } finally { $ErrorActionPreference = $was }
    if (-not $text) { return "" }
    try { $capabilities = $text | ConvertFrom-Json } catch { return "" }
    $name = @(@($capabilities.generators) | ForEach-Object { $_.name } | Where-Object { $_ -match "^Visual Studio $major \d{4}$" }) | Select-Object -First 1
    if ($name) { return [string]$name }
    return ""
}
$cmake = "cmake"
$generator = ""
$freshConfigure = $false
if ($onWindows) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    $studios = @()
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $studios = @(Get-VisualStudios $vswhere)
        # Only a Preview or Insiders Visual Studio installed: that one, rather than "not found".
        if ($studios.Count -eq 0) { $studios = @(Get-VisualStudios $vswhere -Prerelease) }
    }
    if ($studios.Count -eq 0) { throw "Visual Studio 2022 (17.10 or newer) or 2026 with C++ wasn't found. Install it (the free Community edition) with 'Desktop development with C++'." }
    # The build folder's own Visual Studio while it is installed, else the newest. A folder set up with one
    # that has since been uninstalled (2022 replaced by 2026) is set up again for the newest: its
    # configure stopped on the missing generator, every time.
    $vs = $studios[0]
    $cache = Join-Path $build "CMakeCache.txt"
    if (Test-Path -LiteralPath $cache -PathType Leaf) {
        $line = Select-String -LiteralPath $cache -Pattern '^CMAKE_GENERATOR:INTERNAL=(.+)$' | Select-Object -First 1
        $cached = if ($line) { $line.Matches[0].Groups[1].Value.Trim() } else { "" }
        if ($cached -match '^Visual Studio (\d+) ') {
            $cachedMajor = [int]$Matches[1]
            $same = @($studios | Where-Object { ([version]$_.installationVersion).Major -eq $cachedMajor }) | Select-Object -First 1
            if ($same) { $vs = $same }
            else {
                $freshConfigure = $true
                Write-Host "The build folder was set up with $cached, which isn't installed now: setting it up again for Visual Studio $(([version]$vs.installationVersion).Major) (the first build after takes as long as the first one did)." -ForegroundColor Yellow
            }
        }
    }
    $major = ([version]$vs.installationVersion).Major
    $ide = Join-Path $vs.installationPath "Common7\IDE\CommonExtensions\Microsoft"
    # The first CMake that knows this Visual Studio's generator: the PATH's, Visual Studio's own, the usual place's.
    $candidates = @()
    $onPath = Get-Command cmake -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($onPath) { $candidates += $onPath.Source }
    $candidates += @((Join-Path $ide "CMake\CMake\bin\cmake.exe"), (Join-Path $env:ProgramFiles "CMake\bin\cmake.exe")) |
        Where-Object { Test-Path -LiteralPath $_ -PathType Leaf }
    $candidates = @($candidates | Where-Object { $_ } | Select-Object -Unique)
    if ($candidates.Count -eq 0) { throw "CMake wasn't found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'." }
    foreach ($candidate in $candidates) {
        $name = Get-VsGenerator $candidate $major
        if ($name) { $cmake = $candidate; $generator = $name; break }
    }
    if (-not $generator) {
        throw "No CMake found here knows Visual Studio $major's generator ($($candidates -join ', ')). Update Visual Studio and its 'C++ CMake tools for Windows' in the Visual Studio Installer, or install a newer CMake from cmake.org."
    }
    $haveGit = Add-Tool "git" @((Join-Path $env:ProgramFiles "Git\cmd"), (Join-Path $ide "TeamFoundation\Team Explorer\Git\cmd"))
    if (-not $haveGit) { throw "Git wasn't found. Install Git for Windows (git-scm.com), or add 'Git for Windows' in the Visual Studio Installer." }
} elseif (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    throw "CMake isn't installed."
}

# One build at a time in the build folder: two Play .bat files double-clicked together ran two configures
# and two MSBuilds over the same files, and Update.bat's git pull changed the code under a build that was
# compiling it. The lock goes with this process.
New-Item -ItemType Directory -Force -Path $build | Out-Null
try { $buildLock = [IO.File]::Open((Join-Path $build ".build-lock"), 'OpenOrCreate', 'ReadWrite', 'None') }
catch { throw "another build is running in this folder (another Play or Update window): let it finish, then try again" }

if ($Pull) {
    Write-Host "== Getting the latest code" -ForegroundColor Cyan
    # (git's own error on stderr is a terminating error under Stop in Windows PowerShell: the message below was never shown.)
    $was = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & git -C $root rev-parse --git-dir 2>&1 | Out-Null
    $isClone = $LASTEXITCODE -eq 0
    # An update whose window was closed during its pull left git's index.lock behind, and every later
    # update failed on it ("another git process seems to be running"), told only "git pull failed". With
    # no git running, nothing holds it: it goes.
    $indexLock = if ($isClone) { [string](& git -C $root rev-parse --git-path index.lock 2>$null) } else { "" }
    $ErrorActionPreference = $was
    if (-not $isClone) { throw "this folder isn't a git clone (a downloaded source zip?), so it can't update itself: download the new source, or clone it with git" }
    if ($indexLock) {
        if (-not [System.IO.Path]::IsPathRooted($indexLock)) { $indexLock = Join-Path $root $indexLock }
        if ((Test-Path -LiteralPath $indexLock -PathType Leaf) -and -not (Get-Process -Name git -ErrorAction SilentlyContinue)) {
            Write-Host "An earlier update was stopped part-way and left git's lock file behind: removing it." -ForegroundColor Yellow
            Remove-Item -LiteralPath $indexLock -Force
        }
    }
    $scriptBefore = (Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA256).Hash
    & git -C $root pull --ff-only
    if ($LASTEXITCODE -ne 0) { throw "git pull failed (exit code $LASTEXITCODE). If you changed files in the project folder, that's why." }
    # The update changed this script too: the rest is the new one's (PowerShell runs the copy it read when
    # it started, so the new code was built by the old steps, and a fix to them took a second update).
    if ((Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA256).Hash -ne $scriptBefore) {
        Write-Host "The build script was updated too: carrying on with the new one." -ForegroundColor Cyan
        $buildLock.Dispose()  # (the new one takes it)
        $again = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $PSCommandPath)
        if ($All) { $again += "-All" } else { $again += @("-Game", $Game) }
        if ($Disc) { $again += @("-Disc", $Disc) }
        if ($ChooseDisc) { $again += "-ChooseDisc" }
        if ($Run) { $again += "-Run" }  # (not -Play: that would start the old program without the rebuild)
        & (Get-Process -Id $PID).Path @again
        exit $LASTEXITCODE
    }
}

# CMake's configure of the build folder: the generator of the Visual Studio found the first time (as the
# CMake chosen above names it), and a folder set up with an uninstalled Visual Studio set up afresh.
function Invoke-Configure([string[]]$extra) {
    $arguments = @("-S", $root, "-B", $build, "-DQILIN_NATIVE=ON") + $extra
    if ($onWindows -and $script:freshConfigure) {
        # (CMake's own --fresh needs 3.24: its cache and CMakeFiles removed by hand instead.)
        Remove-Item -LiteralPath (Join-Path $build "CMakeCache.txt") -Force
        if (Test-Path -LiteralPath (Join-Path $build "CMakeFiles")) { Remove-Item -LiteralPath (Join-Path $build "CMakeFiles") -Recurse -Force }
        $script:freshConfigure = $false
    }
    if ($onWindows -and -not (Test-Path -LiteralPath (Join-Path $build "CMakeCache.txt") -PathType Leaf)) {
        $arguments += @("-G", $generator, "-A", "x64")
    }
    if (-not $onWindows) { $arguments += "-DCMAKE_BUILD_TYPE=Release" }
    Invoke-Step "Configuring" $cmake $arguments
}

# A disc image (.rvz or .wia, which keep a Wii disc's game partition decrypted; a GameCube .iso) given or
# dropped on a Play .bat, unpacked by this project's own reader (qilin extract, built first) into
# build-game\disc-<game>: it was refused as "incomplete", and only an extracted folder was taken. The
# unpacked folder replaces that game's earlier one only once it is whole and that game's disc, and the
# earlier one is kept when its main.dol is the same (a new copy's newer date would lift the game again).
function Expand-DiscImage([string]$image, [string]$name) {
    $image = (Resolve-Path -LiteralPath $image).ProviderPath
    Write-Host "$image is a disc image: unpacking it here (nothing else is needed: no Dolphin)."
    # (The tools' output shown, not returned with the folder: a function's output is its result.)
    Invoke-Configure @() | Out-Host
    Invoke-Step "Building the disc reader" $cmake @("--build", $build, "--config", "Release", "--target", "qilin", "--parallel") | Out-Host
    $qilin = Find-Program "qilin"
    if (-not $qilin) { throw "built, but qilin$exeSuffix isn't where it should be" }
    $target = Join-Path $build "disc-$name"
    $fresh = "$target.new"
    if (Test-Path -LiteralPath $fresh) { Remove-Item -LiteralPath $fresh -Recurse -Force }
    $size = (Get-Item -LiteralPath $image).Length
    $free = Get-FreeBytes $build
    if ($free -ge 0 -and $free -lt $size + 1GB) {
        throw ("unpacking {0} needs about {1:N1} GB free on the drive holding {2}, and {3:N1} GB are free: free some space, then try again" -f [System.IO.Path]::GetFileName($image), (($size + 1GB) / 1GB), $build, ($free / 1GB))
    }
    Invoke-Step "Unpacking $([System.IO.Path]::GetFileName($image))" $qilin @("extract", $image, "--out", $fresh) -Codes @(0, 4) | Out-Host
    if ($LASTEXITCODE -eq 4) {
        throw "this image keeps the disc encrypted (an .iso or .wbfs of a Wii disc), which this can't read: convert it to RVZ with Dolphin (right-click the game, Convert File, RVZ), or extract it (right-click, Properties, Filesystem, Extract Entire Disc), and give that"
    }
    if (-not (Test-Disc $fresh)) { throw "the image didn't unpack to a whole disc (sys/main.dol, sys/boot.bin, sys/fst.bin and files)" }
    $found = Get-DiscId $fresh
    if (-not (Test-DiscFor $fresh $found $games[$name].Id)) { return $fresh }  # (refused by the caller, which says why)
    if ((Test-Disc $target) -and ((Get-FileHash -LiteralPath (Join-Path $target "sys/main.dol")).Hash -eq (Get-FileHash -LiteralPath (Join-Path $fresh "sys/main.dol")).Hash)) {
        Remove-Item -LiteralPath $fresh -Recurse -Force
        return $target
    }
    if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
    Move-Item -LiteralPath $fresh -Destination $target
    return $target
}

# The games to build, each with its extracted disc: the one used last, else ask.
$discs = [ordered]@{}
if ($All) {
    foreach ($name in $games.Keys) {
        $file = Get-DiscFile $name
        if (Test-Path -LiteralPath $file -PathType Leaf) {
            $last = ([string](Get-Content -LiteralPath $file -Raw)).Trim()
            if (-not (Test-Disc $last)) { Write-Host "$($games[$name].Title): the remembered disc $last is incomplete or moved: skipped." -ForegroundColor Yellow }
            # The folder holding another disc now (another game extracted into it): skipped, as a Play .bat
            # refuses it, rather than lifted as this game's for up to 40 minutes before failing.
            elseif (-not (Test-DiscFor $last (Get-DiscId $last) $games[$name].Id)) { Write-Host "$($games[$name].Title): the remembered disc folder $last now holds the disc $(Get-DiscId $last), not $($games[$name].Title)'s: skipped." -ForegroundColor Yellow }
            else { $discs[$name] = $last }
        }
    }
    if ($discs.Count -eq 0) { throw "no game has been built here yet: double-click one of the Play .bat files first" }
} else {
    if (-not $Disc -and -not $ChooseDisc -and (Test-Path -LiteralPath $discFile -PathType Leaf)) { $Disc = ([string](Get-Content -LiteralPath $discFile -Raw)).Trim() }
    $id = $games[$Game].Id
    while ($true) {
        if (Test-Disc $Disc) {
            $found = Get-DiscId $Disc
            if ($found -eq $id) { break }
            # Another region's or revision's disc of the game (the European Wii Sports, RSPP01) is built
            # with its own library plan, as CMakeLists.txt chooses it; it was refused here.
            if ($found.Length -ge 3 -and $found.Substring(0, 3) -eq $id.Substring(0, 3)) {
                $plan = Get-DiscPlan $Disc $found
                if ($plan) { break }
                Write-Host "$Disc holds $title's disc $found, which can't be built yet: it needs a library plan of its own (data\$found\plan.tsv; see README.md, 'Your disc'). Choose another." -ForegroundColor Yellow
            } else {
                Write-Host "$Disc holds the disc $found, not $title's ($id, USA): choose $title's." -ForegroundColor Yellow
            }
        } elseif ($Disc -and (Test-Path -LiteralPath $Disc -PathType Leaf)) {
            # A file: the disc's sys\main.dol stands for its folder (as the launcher takes it), and a disc image is unpacked.
            $leaf = [System.IO.Path]::GetFileName($Disc)
            $parent = [System.IO.Path]::GetDirectoryName([System.IO.Path]::GetFullPath($Disc))
            if ($leaf -eq "main.dol" -and $parent -and [System.IO.Path]::GetFileName($parent) -eq "sys") { $Disc = [System.IO.Path]::GetDirectoryName($parent); continue }
            if ([System.IO.Path]::GetExtension($Disc) -match '^\.(rvz|wia|iso|gcm|wbfs|gcz|ciso)$') { $Disc = Expand-DiscImage $Disc $Game; continue }
            Write-Host "$Disc is a file, not a disc: give the extracted disc's folder or a disc image (.rvz, .wia)." -ForegroundColor Yellow
        } elseif ($Disc) {
            if ((Split-Path -Leaf $Disc) -eq "sys" -and (Test-Path -LiteralPath (Join-Path $Disc "main.dol") -PathType Leaf)) { $Disc = Split-Path -Parent $Disc; continue }
            # Dolphin's Extract Entire Disc puts the game's partition in DATA (the launcher takes either).
            if (Test-Disc (Join-Path $Disc "DATA")) { $Disc = Join-Path $Disc "DATA"; continue }
            Write-Host "$Disc is incomplete: choose the folder Dolphin's Extract Entire Disc made (it holds sys/main.dol, sys/boot.bin, sys/fst.bin and files)." -ForegroundColor Yellow
        }
        if (-not $onWindows) { throw "give the extracted disc with -Disc <folder>" }
        Add-Type -AssemblyName System.Windows.Forms
        $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
        $dialog.Description = "Choose your extracted $title disc (USA, $($games[$Game].Id)): the folder that holds sys and files (Dolphin: Extract Entire Disc). A .rvz or .wia image: drop it on the Play .bat instead."
        $dialog.ShowNewFolderButton = $false
        if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { throw "no disc folder chosen" }
        $Disc = $dialog.SelectedPath
    }
    $discs[$Game] = (Resolve-Path -LiteralPath $Disc).ProviderPath  # (a network folder's own path, not PowerShell's FileSystem::\\server form)
}

# A game being played can't be rebuilt on Windows (its program can't be replaced while it runs): said
# now, not as the linker's LNK1104 at the end of a build of up to 40 minutes.
if ($onWindows) {
    foreach ($name in $discs.Keys) {
        if (Get-RunningProgram (Find-Program $name)) { throw "$($games[$name].Title) is running: close it, then try again (its program can't be rebuilt while it runs)" }
    }
}
# Room for the build, checked first: a full drive stopped it deep into compiling, with the compiler's
# "No space left on device" among pages of output. A first build of a game (the launcher's build_space_mb,
# 2 GB, for the lifted code and its objects) needs more than a rebuild of what changed.
$need = [int64]0
foreach ($name in $discs.Keys) { $need += $(if (Find-Program $name) { 512MB } else { 2GB }) }
$free = Get-FreeBytes $build
if ($free -ge 0 -and $free -lt $need) {
    throw ("the drive holding {0} has {1:N1} GB free, and the build needs about {2:N1} GB: free some space, then try again" -f $build, ($free / 1GB), ($need / 1GB))
}

# Built for this PC's own processor (QILIN_NATIVE: AVX2 and FMA where it has them).
$configure = @()
foreach ($name in $discs.Keys) { $configure += "-D$($games[$name].Variable)=$(Join-Path $discs[$name] 'sys\main.dol')" }
Invoke-Configure $configure
foreach ($name in $discs.Keys) {
    $t = $games[$name].Title
    Invoke-Step "Building $t (the first time lifts and compiles the whole game: 10 to 40 minutes)" $cmake @("--build", $build, "--config", "Release", "--target", $name, "--parallel")
    $program = Find-Program $name
    if (-not $program) { throw "built, but $name$exeSuffix isn't where it should be" }
    # Commit the selection only after both compilation and finding the output succeed.
    $file = Get-DiscFile $name
    Set-Content -LiteralPath "$file.tmp" -Value $discs[$name] -Encoding UTF8
    Move-Item -LiteralPath "$file.tmp" -Destination $file -Force
    Write-Host "Built: $program" -ForegroundColor Green
    if ($Run -and -not $All) {
        Write-Host "Starting $t..."
        Start-Process -FilePath $program -ArgumentList (Format-Argument $discs[$name]) -WorkingDirectory (Split-Path -Parent $program)
    } else {
        Write-Host "Run it with:  & `"$program`" `"$($discs[$name])`""
    }
}
