# Parse our launchers on every machine with PowerShell, without game files.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
foreach ($relative in @("tools/build-rp.ps1", "tools/player-kit/android-builder/build.ps1")) {
    $tokens = $null
    $parseErrors = $null
    $null = [System.Management.Automation.Language.Parser]::ParseFile(
        (Join-Path $root $relative), [ref]$tokens, [ref]$parseErrors)
    if ($parseErrors.Count) {
        throw "${relative}: $($parseErrors | Out-String)"
    }
    Write-Host "Parsed $relative"
}

# build-rp.ps1's own helpers, taken from its parsed text and run here (without starting a build).
$ast = [System.Management.Automation.Language.Parser]::ParseFile(
    (Join-Path $root "tools/build-rp.ps1"), [ref]$null, [ref]$null)
foreach ($name in @("Test-Disc", "Get-DiscId", "Get-DiscPlan", "Format-Argument", "Get-VsGenerator", "Test-DiscFor", "Get-FreeBytes")) {
    $definition = $ast.Find({ param($node)
        $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name }, $true)
    if (-not $definition) { throw "build-rp.ps1 has no function $name" }
    . ([ScriptBlock]::Create($definition.Extent.Text))
}
# A disc at a drive's root keeps its backslash: "E:\" alone would end in an escaped quote.
$cases = @(
    @('E:\', '"E:\\"'),
    @('D:\Wii Sports', '"D:\Wii Sports"'),
    @('C:\a b\\', '"C:\a b\\\\"')
)
foreach ($case in $cases) {
    $quoted = Format-Argument $case[0]
    if ($quoted -ne $case[1]) { throw "Format-Argument '$($case[0])' gave $quoted, not $($case[1])" }
}
# A disc folder whose name is a wildcard pattern to PowerShell ("[RSPE01]") is still found.
$scratch = Join-Path ([System.IO.Path]::GetTempPath()) ("rp-ps-test-" + [guid]::NewGuid())
$disc = Join-Path $scratch "Wii Sports [RSPE01]"
try {
    foreach ($d in @("files", "sys")) { $null = [System.IO.Directory]::CreateDirectory((Join-Path $disc $d)) }
    foreach ($f in @("sys/main.dol", "sys/fst.bin")) { Set-Content -LiteralPath (Join-Path $disc $f) -Value "x" }
    if (Test-Disc $disc) { throw "Test-Disc took a disc without sys/boot.bin (the game can't start from it)" }
    [System.IO.File]::WriteAllBytes((Join-Path $disc "sys/boot.bin"), [byte[]](0x52, 0x53, 0x50, 0x45, 0x30, 0x31, 0, 1, 0x5D, 0x1C))
    if (-not (Test-Disc $disc)) { throw "Test-Disc didn't find the disc in $disc" }
    $id = Get-DiscId $disc
    if ($id -ne "RSPE01") { throw "Get-DiscId read '$id', not RSPE01" }
    if (Test-Disc (Join-Path $scratch "missing")) { throw "Test-Disc found a disc in a missing folder" }
    # Another region's disc of the game with a plan of its own (the European Wii Sports) is built; one without isn't.
    [System.IO.File]::WriteAllBytes((Join-Path $disc "sys/boot.bin"), [byte[]](0x52, 0x53, 0x50, 0x50, 0x30, 0x31, 0, 1))
    if (-not (Get-DiscPlan $disc "RSPP01")) { throw "Get-DiscPlan found no plan for the European Wii Sports (data/RSPP01)" }
    [System.IO.File]::WriteAllBytes((Join-Path $disc "sys/boot.bin"), [byte[]](0x52, 0x53, 0x50, 0x4A, 0x30, 0x31, 0, 1))
    if (Get-DiscPlan $disc "RSPJ01") { throw "Get-DiscPlan found a plan for a Japanese Wii Sports, which has none" }
    # Update.bat's remembered discs: a folder holding another game's disc now, or a region without a plan, is
    # not that game's; its own disc, or another region's with a plan, is.
    if (Test-DiscFor $disc "RSPJ01" "RSPE01") { throw "Test-DiscFor took a Japanese Wii Sports disc, which has no plan, as Wii Sports" }
    if (Test-DiscFor $disc "RHAE01" "RSPE01") { throw "Test-DiscFor took Wii Play's disc as Wii Sports" }
    if (-not (Test-DiscFor $disc "RSPE01" "RSPE01")) { throw "Test-DiscFor refused Wii Sports' own disc" }
    [System.IO.File]::WriteAllBytes((Join-Path $disc "sys/boot.bin"), [byte[]](0x52, 0x53, 0x50, 0x50, 0x30, 0x31, 0, 1))
    if (-not (Test-DiscFor $disc "RSPP01" "RSPE01")) { throw "Test-DiscFor refused the European Wii Sports, which has a plan" }
    # The free space before a build: the scratch folder's drive has some.
    if ((Get-FreeBytes $scratch) -le 0) { throw "Get-FreeBytes found no free space on the drive holding $scratch" }
    # Visual Studio's generator as the CMake found names it, or none: a CMake that doesn't know it (an older
    # one on the PATH, without Visual Studio 2026's) is passed over for the next.
    if (($PSVersionTable.PSEdition -eq "Desktop") -or $IsWindows) {
        $fake = Join-Path $scratch "cmake.cmd"
        Set-Content -LiteralPath $fake -Encoding ASCII -Value '@echo {"generators":[{"name":"Ninja"},{"name":"Visual Studio 17 2022"}]}'
        $name = Get-VsGenerator $fake 17
        if ($name -ne "Visual Studio 17 2022") { throw "Get-VsGenerator gave '$name' for Visual Studio 17, not its generator" }
        if (Get-VsGenerator $fake 18) { throw "Get-VsGenerator took a CMake that doesn't know Visual Studio 18's generator" }
        Set-Content -LiteralPath $fake -Encoding ASCII -Value '@exit /b 1'
        if (Get-VsGenerator $fake 17) { throw "Get-VsGenerator took a CMake whose capabilities failed" }
    }
} finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Host "build-rp.ps1's helpers: ok"
