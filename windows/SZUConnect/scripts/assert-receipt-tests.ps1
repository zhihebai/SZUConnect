# Offline fixtures only. No application or tray interaction.
param([string]$OutputDir = [IO.Path]::GetTempPath())
. (Join-Path $PSScriptRoot 'windows-common.ps1')
$version = [pscustomobject]@{Version = '1.2.0'; Build = '50'}
$labels = ('home home-dark home-large details details-dark history history-search split-560 split-680 login ' +
    'detection general login-large help help-search about licenses proxy network-short home-125 home-150 ' +
    'home-175 home-200 login-max').Split(' ')
$dpis = @{'home-125' = 120; 'home-150' = 144; 'home-175' = 168; 'home-200' = 192}
$frames = foreach ($label in $labels) {
    $scale = if ($label -eq 'login-max') { 2 } elseif ($label -like '*-large') { 1.5 } else { 1 }
    $dpi = if ($dpis.ContainsKey($label)) { $dpis[$label] } else { 96 }
    [pscustomobject]@{page = $label; file = "receipt.json.ui-$label.bmp"; width = 64; height = 64; dpi = $dpi
        textScale = $scale; dark = $label.EndsWith('-dark'); bytes = 16438; inkPixels = 16}
}
$baseline = [pscustomobject]@{
    schemaVersion = 3; version = $version.Version; build = $version.Build; mode = 'offlineSmoke'; passed = $true
    fakeAuthPassed = $true; failure = ''; formalServicesCreated = 0
    nativePaintedPages = @('settings', 'connection', 'records', 'help', 'about')
    isolation = [pscustomobject]@{
        passed = $true; productionStorageAccesses = 0; vaultAccesses = 0; networkCalls = 0
        wifiCalls = 0; watchersStarted = 0; autostartWrites = 0
    }
    checks = [pscustomobject]@{
        windowCreated = $true; canvasInitialized = $true; cleanShutdown = $true
        renderFrames = 5; sceneWidgets = 1; fakeProbeCalls = 1; fakeAuthSubmissions = 1
        interactionChecks = 30; nativeEditChecks = 6; hiddenFramesPrepared = 4
        pressCycles = 200; toolWindowsChecked = 3; checkedLayouts = 24; windowPresentationsChecked = 6
        backgroundChangeMessages = 40; backgroundChangeRebuilds = 0; backgroundModelUpdates = 4
        backgroundLatestPresentations = 4; backgroundUiaBlocks = 4; backgroundUiaVisibleInvocations = 4
    }
    visualQA = [pscustomobject]@{available = $true; renderer = 'direct2d-wic'; expectedFrames = 24; frames = $frames}
}
$validJson = $baseline | ConvertTo-Json -Depth 10 -Compress
Assert-SzuReceipt ($validJson | ConvertFrom-Json) $version
$script:rejections = 0
function Expect-ReceiptRejection([string]$Name, [scriptblock]$Change, [string]$Path = '') {
    $item = $validJson | ConvertFrom-Json
    & $Change $item
    try { Assert-SzuReceipt $item $version -ReceiptPath $Path }
    catch { ++$script:rejections; return }
    throw "Invalid smoke evidence accepted: $Name."
}
foreach ($group in @('checks', 'isolation')) {
    foreach ($field in $baseline.$group.PSObject.Properties.Name) {
        Expect-ReceiptRejection "$group.$field absent" { param($r) $r.$group.PSObject.Properties.Remove($field) }
        Expect-ReceiptRejection "$group.$field string" { param($r) $r.$group.$field = [string]$r.$group.$field }
        Expect-ReceiptRejection "$group.$field incorrect" {
            param($r)
            if ($r.$group.$field -is [bool]) { $r.$group.$field = $false }
            elseif ($r.$group.$field -eq 0) { $r.$group.$field = 1 }
            else { $r.$group.$field = 0 }
        }
    }
}
Expect-ReceiptRejection 'legacy schema' { param($r) $r.schemaVersion = 2 }
Expect-ReceiptRejection 'failure' { param($r) $r.failure = 'hidden' }
Expect-ReceiptRejection 'build type' { param($r) $r.build = 50 }
Expect-ReceiptRejection 'wrong version' { param($r) $r.version = '1.1.0' }
Expect-ReceiptRejection 'formal services type' { param($r) $r.formalServicesCreated = $false }
Expect-ReceiptRejection 'result type' { param($r) $r.passed = 1 }
Expect-ReceiptRejection 'fake login' { param($r) $r.fakeAuthPassed = $false }
Expect-ReceiptRejection 'duplicate page' { param($r) $r.nativePaintedPages[1] = 'help' }
Expect-ReceiptRejection 'renderer' { param($r) $r.visualQA.renderer = 'screen' }
Expect-ReceiptRejection 'capture unavailable' { param($r) $r.visualQA.available = $false }
Expect-ReceiptRejection 'count string' { param($r) $r.visualQA.expectedFrames = '24' }
Expect-ReceiptRejection 'missing scene' { param($r) $r.visualQA.frames = $r.visualQA.frames[0..22] }
Expect-ReceiptRejection 'scene order' { param($r) [array]::Reverse($r.visualQA.frames) }
Expect-ReceiptRejection 'wrong filename' { param($r) $r.visualQA.frames[0].file = '../escaped.bmp' }
Expect-ReceiptRejection 'dark' { param($r) $r.visualQA.frames[1].dark = $false }
Expect-ReceiptRejection 'scale type' { param($r) $r.visualQA.frames[12].textScale = '1.5' }
Expect-ReceiptRejection 'max text size' { param($r) $r.visualQA.frames[23].textScale = 1.5 }
Expect-ReceiptRejection 'missing dpi' { param($r) $r.visualQA.frames[21].dpi = 96 }
Expect-ReceiptRejection 'size' { param($r) $r.visualQA.frames[10].width = 63 }
Expect-ReceiptRejection 'oversize' { param($r) $r.visualQA.frames[10].height = 2049 }
Expect-ReceiptRejection 'ink' { param($r) $r.visualQA.frames[2].inkPixels = 15 }
Expect-ReceiptRejection 'impossible ink' { param($r) $r.visualQA.frames[2].inkPixels = 4096 }
Expect-ReceiptRejection 'length' { param($r) $r.visualQA.frames[3].bytes = 0 }
Expect-ReceiptRejection 'total budget' {
    param($r)
    foreach ($f in $r.visualQA.frames[0..2]) { $f.width = 2048; $f.height = 2048; $f.bytes = 16777270 }
}

$root = Get-SzuExternalDirectory $OutputDir (Get-SzuContext).Repo
$dir = Join-Path $root ('receipt-check-' + [Guid]::NewGuid().ToString('N'))
$created = [Collections.Generic.List[string]]::new()
function Write-ReceiptFixture([string]$Path, [byte[]]$Bytes) {
    $stream = [IO.File]::Open($Path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try { $created.Add($Path); $stream.Write($Bytes, 0, $Bytes.Length) } finally { $stream.Dispose() }
}
[IO.Directory]::CreateDirectory($dir) | Out-Null
try {
    $path = Join-Path $dir 'receipt.json'
    Write-ReceiptFixture $path ([Text.Encoding]::UTF8.GetBytes($validJson))
    $bmp = [byte[]]::new(16438)
    $bmp[0] = 66; $bmp[1] = 77
    [BitConverter]::GetBytes([int]$bmp.Length).CopyTo($bmp, 2)
    $bmp[10] = 54; $bmp[14] = 40; $bmp[18] = 64
    [BitConverter]::GetBytes([int]-64).CopyTo($bmp, 22)
    $bmp[26] = 1; $bmp[28] = 32
    for ($i = 1; $i -le 16; ++$i) { $bmp[54 + $i * 4] = 1 }
    $bmp[54 + 17 * 4 + 3] = 255
    foreach ($frame in $frames) { Write-ReceiptFixture (Join-Path $dir $frame.file) $bmp }
    Assert-SzuReceipt ($validJson | ConvertFrom-Json) $version -ReceiptPath $path
    Expect-ReceiptRejection 'wrong bitmap ink' { param($r) $r.visualQA.frames[0].inkPixels = 17 } $path
    foreach ($offset in @(0, 2, 10, 14, 18, 22, 26, 28, 30, 58)) {
        $bad = $bmp.Clone()
        $bad[$offset] = $bad[$offset] -bxor 1
        $other = Join-Path $dir "case-$offset.json"
        Write-ReceiptFixture "$other.ui-home.bmp" $bad
        if ([SZUConnect.SmokeFrameV3]::Matches("$other.ui-home.bmp", 64, 64, 16)) { throw "Malformed BMP accepted at $offset." }
        ++$script:rejections
    }
    $missing = Join-Path $dir 'missing.json'
    Expect-ReceiptRejection 'missing file' {
        param($r)
        foreach ($f in $r.visualQA.frames) { $f.file = "missing.json.ui-$($f.page).bmp" }
    } $missing
} finally {
    foreach ($file in $created) { [IO.File]::Delete($file) }
    [IO.Directory]::Delete($dir, $false)
}
Write-Host "Offline receipt checks passed, $script:rejections negative cases."
