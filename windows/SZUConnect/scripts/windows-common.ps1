# Shared build/package helpers. All generated data stays outside the repository.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Get-SzuContext {
    $project = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
    $repo = [IO.Path]::GetFullPath((Split-Path -Parent (Split-Path -Parent $project)))
    $digest = [Security.Cryptography.SHA256]::Create()
    try {
        $id = [BitConverter]::ToString($digest.ComputeHash([Text.Encoding]::UTF8.GetBytes($project))).Replace('-', '').Substring(0, 12).ToLowerInvariant()
    } finally { $digest.Dispose() }
    return [pscustomobject]@{ Project = $project; Repo = $repo; DefaultBuildDir = (Join-Path ([IO.Path]::GetTempPath()) "SZUConnect-build\$id\windows-x64") }
}

function Assert-SzuWindows {
    if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT) {
        throw 'This script requires Windows. Portable core tests do not replace the Windows build or native smoke check.'
    }
}

function Get-SzuExternalDirectory([string]$Path, [string]$Repo) {
    if ([string]::IsNullOrWhiteSpace($Path)) { throw 'An output directory is required.' }
    $separators = [char[]]@([IO.Path]::DirectorySeparatorChar, [IO.Path]::AltDirectorySeparatorChar)
    $normalized = [IO.Path]::GetFullPath($Path)
    if ($normalized -eq [IO.Path]::GetPathRoot($normalized)) { throw 'A filesystem root cannot be a build or output directory.' }
    $full = $normalized.TrimEnd($separators)
    $root = [IO.Path]::GetFullPath($Repo).TrimEnd($separators)
    if ($full.Equals($root, [StringComparison]::OrdinalIgnoreCase) -or
        $full.StartsWith($root + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Build, report and package directories must be outside the repository.'
    }
    $cursor = $full
    while ($cursor) {
        if (Test-Path -LiteralPath $cursor) {
            $item = Get-Item -LiteralPath $cursor -Force
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Output directories cannot use reparse-point ancestors.' }
            if ($cursor -eq $full -and -not $item.PSIsContainer) { throw 'Output path is not a directory.' }
        }
        $parent = [IO.Path]::GetDirectoryName($cursor)
        if ($parent -eq $cursor) { break }
        $cursor = $parent
    }
    return $full
}

function Read-SzuUtf8([string]$Path) { return [IO.File]::ReadAllText($Path, [Text.UTF8Encoding]::new($false, $true)) }
function Write-SzuUtf8([string]$Path, [string]$Text) { [IO.File]::WriteAllText($Path, $Text, [Text.UTF8Encoding]::new($false)) }

function Get-SzuVersion($Context) {
    $cmake = Read-SzuUtf8 (Join-Path $Context.Project 'CMakeLists.txt')
    $versionMatches = [regex]::Matches($cmake, '(?m)^\s*project\(SZUConnect\s+VERSION\s+(\d+)\.(\d+)\.(\d+)\.(\d+)\s')
    if ($versionMatches.Count -ne 1) { throw 'CMakeLists.txt must define one four-part SZUConnect project version.' }
    $parts = @(1..4 | ForEach-Object { [int]$versionMatches[0].Groups[$_].Value })
    $version = ($parts[0..2] -join '.')
    $build = [string]$parts[3]
    $numeric = ($parts -join '.')
    $rc = Read-SzuUtf8 (Join-Path $Context.Project 'resources/SZUConnect.rc')
    foreach ($field in 'FILEVERSION', 'PRODUCTVERSION') {
        $resourceMatch = [regex]::Match($rc, "(?m)^\s*$field\s+(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*$")
        if (-not $resourceMatch.Success -or ((1..4 | ForEach-Object { [int]$resourceMatch.Groups[$_].Value }) -join '.') -ne $numeric) {
            throw "$field does not match the CMake project version."
        }
    }
    $controller = Read-SzuUtf8 (Join-Path $Context.Project 'app/controller.hpp')
    if (-not [regex]::IsMatch($controller, 'kVersion\s*=\s*"' + [regex]::Escape($version) + '"') -or
        -not [regex]::IsMatch($controller, 'kBuild\s*=\s*"' + [regex]::Escape($build) + '"')) { throw 'The app version constants do not match CMake.' }
    [xml]$manifest = Read-SzuUtf8 (Join-Path $Context.Project 'resources/app.manifest')
    if ([string]$manifest.assembly.assemblyIdentity.version -ne $numeric) { throw 'The app manifest version does not match CMake.' }
    return [pscustomobject]@{ Version = $version; Build = $build; Numeric = $numeric; Parts = $parts }
}

function Get-SzuExecutable([string]$BuildDir, [string]$Configuration, $Version) {
    $path = Join-Path $BuildDir "$Configuration/SZUConnect.exe"
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw 'SZUConnect.exe was not built in the requested build directory.' }
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($path)
    $file = @($info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart, $info.FilePrivatePart) -join '.'
    $product = @($info.ProductMajorPart, $info.ProductMinorPart, $info.ProductBuildPart, $info.ProductPrivatePart) -join '.'
    if ($file -ne $Version.Numeric -or $product -ne $Version.Numeric -or
        $info.FileVersion -ne $Version.Numeric -or $info.ProductVersion -ne $Version.Version) {
        throw 'Executable version resources do not match the source version.'
    }
    $stream = [IO.File]::OpenRead($path)
    $reader = [IO.BinaryReader]::new($stream)
    try {
        $stream.Position = 0x3c
        $offset = $reader.ReadInt32()
        if ($offset -lt 0 -or $offset + 6 -gt $stream.Length) { throw 'Invalid PE header.' }
        $stream.Position = $offset
        if ($reader.ReadUInt32() -ne 0x00004550 -or $reader.ReadUInt16() -ne 0x8664) { throw 'The package requires a Windows x64 executable.' }
    } finally { $reader.Dispose(); $stream.Dispose() }
    return [pscustomobject]@{ Path = $path; Sha256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant(); FileVersion = $file }
}

function Invoke-SzuNative([string]$Program, [string[]]$Arguments, [string]$Label) {
    & $Program @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$Label failed (exit $LASTEXITCODE)." }
}

function Get-SzuPython {
    $command = Get-Command python -ErrorAction SilentlyContinue
    if ($command) { return [pscustomobject]@{ Program = $command.Source; Prefix = @('-B', '-X', 'utf8') } }
    $command = Get-Command py -ErrorAction SilentlyContinue
    if ($command) { return [pscustomobject]@{ Program = $command.Source; Prefix = @('-3', '-B', '-X', 'utf8') } }
    throw 'Python 3 is required for fixture, shared-resource and ZIP checks. Install Python 3 or use the Windows CI artifact.'
}

function Assert-SzuReceipt($Receipt, $Version, [string]$ReceiptPath = '') {
    function Require-SzuFields($Object, [string[]]$Fields) {
        if ($Object -isnot [pscustomobject] -or $Object -is [array]) { throw 'Invalid smoke object.' }
        foreach ($key in $Fields) {
            if (-not $Object.PSObject.Properties[$key] -or $Object.PSObject.Properties[$key].Name -cne $key) {
                throw "Smoke receipt is missing $key."
            }
        }
    }
    function Assert-SzuCount($Value, [long]$Minimum, [long]$Maximum, [string]$Field) {
        if (($Value -isnot [int] -and $Value -isnot [long]) -or $Value -lt $Minimum -or $Value -gt $Maximum) {
            throw "Invalid native smoke count for $Field."
        }
    }
    Require-SzuFields $Receipt @('schemaVersion', 'version', 'build', 'mode', 'passed', 'failure', 'nativePaintedPages',
        'fakeAuthPassed', 'formalServicesCreated', 'checks', 'isolation', 'visualQA')
    Assert-SzuCount $Receipt.schemaVersion 3 3 'schemaVersion'
    Assert-SzuCount $Receipt.formalServicesCreated 0 0 'formalServicesCreated'
    if ($Receipt.version -isnot [string] -or $Receipt.version -cne $Version.Version -or
        $Receipt.build -isnot [string] -or $Receipt.build -cne $Version.Build -or
        $Receipt.mode -isnot [string] -or $Receipt.mode -cne 'offlineSmoke' -or
        $Receipt.failure -isnot [string] -or $Receipt.failure.Length -ne 0 -or
        $Receipt.passed -isnot [bool] -or -not $Receipt.passed -or
        $Receipt.fakeAuthPassed -isnot [bool] -or -not $Receipt.fakeAuthPassed) {
        throw 'Smoke receipt version, mode or outcome is invalid.'
    }
    $pages = $Receipt.nativePaintedPages
    if ($pages -isnot [array] -or $pages.Length -ne 5) { throw 'Native smoke page count is invalid.' }
    foreach ($page in @('connection', 'records', 'settings', 'help', 'about')) {
        if ($pages -cnotcontains $page) { throw "Missing painted native page $page." }
    }
    $isolated = $Receipt.isolation
    $zero = @('productionStorageAccesses', 'vaultAccesses', 'networkCalls', 'wifiCalls', 'watchersStarted', 'autostartWrites')
    Require-SzuFields $isolated (@('passed') + $zero)
    if ($isolated.passed -isnot [bool] -or -not $isolated.passed) { throw 'Smoke isolation did not pass.' }
    foreach ($field in $zero) { Assert-SzuCount $isolated.$field 0 0 $field }

    $checks = $Receipt.checks
    $flags = @('windowCreated', 'canvasInitialized', 'cleanShutdown')
    $minimum = @{renderFrames = 5; sceneWidgets = 1; fakeProbeCalls = 1; interactionChecks = 30; nativeEditChecks = 6; hiddenFramesPrepared = 4}
    $exact = @{
        fakeAuthSubmissions = 1; pressCycles = 200; toolWindowsChecked = 3; checkedLayouts = 24; windowPresentationsChecked = 6
        backgroundChangeMessages = 40; backgroundChangeRebuilds = 0; backgroundModelUpdates = 4
        backgroundLatestPresentations = 4; backgroundUiaBlocks = 4; backgroundUiaVisibleInvocations = 4
    }
    Require-SzuFields $checks ($flags + @($minimum.Keys) + @($exact.Keys))
    foreach ($field in $flags) {
        if ($checks.$field -isnot [bool] -or -not $checks.$field) { throw "Native smoke check failed for $field." }
    }
    foreach ($field in $minimum.Keys) { Assert-SzuCount $checks.$field $minimum[$field] ([int]::MaxValue) $field }
    foreach ($field in $exact.Keys) { Assert-SzuCount $checks.$field $exact[$field] $exact[$field] $field }

    $expected = @('home', 'home-dark', 'home-large', 'details', 'details-dark', 'history', 'history-search',
        'split-560', 'split-680', 'login', 'detection', 'general', 'login-large', 'help', 'help-search', 'about',
        'licenses', 'proxy', 'network-short', 'home-125', 'home-150', 'home-175', 'home-200', 'login-max')
    $qa = $Receipt.visualQA
    Require-SzuFields $qa @('available', 'renderer', 'expectedFrames', 'frames')
    Assert-SzuCount $qa.expectedFrames $expected.Length $expected.Length 'expectedFrames'
    if ($qa.available -isnot [bool] -or -not $qa.available -or $qa.renderer -isnot [string] -or
        $qa.renderer -cne 'direct2d-wic' -or $qa.frames -isnot [array] -or $qa.frames.Length -ne $expected.Length) {
        throw 'Native visual evidence is incomplete.'
    }
    $basename = if ($ReceiptPath) { [IO.Path]::GetFileName($ReceiptPath) } else { 'receipt.json' }
    $dpis = @{'home-125' = 120; 'home-150' = 144; 'home-175' = 168; 'home-200' = 192}
    $total = 0L
    for ($i = 0; $i -lt $expected.Length; ++$i) {
        $frame = $qa.frames[$i]
        Require-SzuFields $frame @('page', 'file', 'width', 'height', 'dpi', 'textScale', 'dark', 'bytes', 'inkPixels')
        $label = $expected[$i]
        $dpi = if ($dpis.ContainsKey($label)) { $dpis[$label] } else { 96 }
        $scale = if ($label -eq 'login-max') { 2 } elseif ($label.EndsWith('-large')) { 1.5 } else { 1 }
        if ($frame.page -isnot [string] -or $frame.page -cne $label -or $frame.file -isnot [string] -or
            $frame.file -cne "$basename.ui-$label.bmp" -or $frame.dark -isnot [bool] -or $frame.dark -ne $label.EndsWith('-dark') -or
            ($frame.textScale -isnot [int] -and $frame.textScale -isnot [long] -and $frame.textScale -isnot [double] -and
             $frame.textScale -isnot [decimal]) -or [double]$frame.textScale -ne $scale) {
            throw "Invalid visual frame metadata for $label."
        }
        Assert-SzuCount $frame.dpi $dpi $dpi "$label DPI"
        Assert-SzuCount $frame.width 64 2048 "$label width"
        Assert-SzuCount $frame.height 64 2048 "$label height"
        $pixels = $frame.width * $frame.height
        $bytes = 54 + 4 * $pixels
        Assert-SzuCount $frame.bytes $bytes $bytes "$label bytes"
        Assert-SzuCount $frame.inkPixels 16 ($pixels - 1) "$label ink"
        $total += $bytes
        if ($total -gt 48MB) { throw 'Native smoke bitmap budget exceeded.' }
    }
    if (-not $ReceiptPath) { return }
    if (-not ('SZUConnect.SmokeFrameV3' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.IO;
namespace SZUConnect {
    public static class SmokeFrameV3 {
        public static bool Matches(string path, int width, int height, int ink) {
            if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0) return false;
            int length = 54 + width * height * 4;
            using (var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read))
            using (var reader = new BinaryReader(file)) {
                if (file.Length != length || reader.ReadUInt16() != 0x4D42 || reader.ReadInt32() != length) return false;
                file.Position = 10;
                if (reader.ReadInt32() != 54 || reader.ReadInt32() != 40 ||
                    reader.ReadInt32() != width || reader.ReadInt32() != -height ||
                    reader.ReadUInt16() != 1 || reader.ReadUInt16() != 32 || reader.ReadInt32() != 0) return false;
                file.Position = 54;
                var data = reader.ReadBytes(length - 54);
                if (data.Length != length - 54) return false;
                for (int i = 4; i < data.Length; i += 4) {
                    if (data[i] != data[0] || data[i+1] != data[1] || data[i+2] != data[2]) --ink;
                }
                return ink == 0;
            }
        }
    }
}
'@
    }
    foreach ($frame in $qa.frames) {
        $path = $ReceiptPath + '.ui-' + $frame.page + '.bmp'
        if (-not [SZUConnect.SmokeFrameV3]::Matches($path, $frame.width, $frame.height, $frame.inkPixels)) {
            throw "Native smoke bitmap does not match the receipt for $($frame.page)."
        }
    }
}
