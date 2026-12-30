$ErrorActionPreference = 'Stop'
$out = Join-Path $PSScriptRoot 'bin'
$csc = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path $csc)) { throw "csc.exe not found: $csc" }
New-Item -ItemType Directory -Force -Path $out | Out-Null

$source = Join-Path $PSScriptRoot 'OfflineLauncher.cs'
$memorySource = Join-Path $PSScriptRoot 'MemoryPayload.cs'
$legacySource = Join-Path $PSScriptRoot 'LegacyPayload.cs'
$legacyZip = Join-Path $PSScriptRoot 'legacy_payload.zip'
$manifest = Join-Path $PSScriptRoot 'app.manifest'
$artwork = Join-Path $PSScriptRoot 'assets\zlyq_isnet.png'
$rightArtwork = Join-Path $PSScriptRoot 'assets\right_meme.png'
$icon = Join-Path $PSScriptRoot 'assets\app.ico'
$payloadRoot = Join-Path $PSScriptRoot 'payload'

# The two reflection-loader blobs must be newer than the DLLs they were made
# from. They are build inputs (not files the launcher writes at runtime).
$shellcode = @('TarkovLauncherBypass.srdi.bin', 'TarkovAddons.srdi.bin')
$entries = New-Object 'System.Collections.Generic.List[object]'
foreach ($name in $shellcode) {
    $path = Join-Path $payloadRoot $name
    if (-not (Test-Path -LiteralPath $path)) { throw "missing reflection blob: $path" }
    $dll = Join-Path $payloadRoot ($name -replace '\.srdi\.bin$', '.dll')
    if ((Test-Path -LiteralPath $dll) -and
        ((Get-Item -LiteralPath $dll).LastWriteTimeUtc -gt (Get-Item -LiteralPath $path).LastWriteTimeUtc)) {
        throw "$name is older than $dll; regenerate the reflection blob first"
    }
    $entries.Add([pscustomobject]@{ Name = $name.ToLowerInvariant(); Path = $path })
}

$ta = Join-Path $payloadRoot 'ta'
if (-not (Test-Path -LiteralPath $ta)) { throw "missing payload ta directory: $ta" }
Get-ChildItem -LiteralPath $ta -Recurse -File | Where-Object {
    $_.Extension -notin '.pdb', '.map', '.log', '.md' -and
    $_.Name -notmatch '^tarkovaddons.*_log\.txt$'
} | ForEach-Object {
    $rel = 'ta/' + $_.FullName.Substring($ta.Length).TrimStart('\').Replace('\', '/')
    $entries.Add([pscustomobject]@{ Name = $rel.ToLowerInvariant(); Path = $_.FullName })
}
$entries = @($entries | Sort-Object Name)

# Uncompressed bundle: int32 count, then [uint16 nameLen][name utf8][int32 size][data].
$raw = New-Object System.IO.MemoryStream
$bundle = New-Object System.IO.BinaryWriter($raw, (New-Object System.Text.UTF8Encoding($false)), $true)
$bundle.Write([int32]$entries.Count)
foreach ($entry in $entries) {
    $nameBytes = [System.Text.Encoding]::UTF8.GetBytes($entry.Name)
    $data = [System.IO.File]::ReadAllBytes($entry.Path)
    $bundle.Write([uint16]$nameBytes.Length)
    $bundle.Write($nameBytes)
    $bundle.Write([int32]$data.Length)
    $bundle.Write($data)
}
$bundle.Flush()
$rawBytes = $raw.ToArray()
$bundle.Dispose()
$raw.Dispose()

$compressed = New-Object System.IO.MemoryStream
$deflate = New-Object System.IO.Compression.DeflateStream(
    $compressed, [System.IO.Compression.CompressionMode]::Compress, $true)
$deflate.Write($rawBytes, 0, $rawBytes.Length)
$deflate.Dispose()
$compressedBytes = $compressed.ToArray()
$compressed.Dispose()

# Embedded archive: "KMP1", version, raw size, compressed size, reserved, deflate data.
$archive = New-Object System.IO.MemoryStream
$writer = New-Object System.IO.BinaryWriter($archive)
$writer.Write([System.Text.Encoding]::ASCII.GetBytes('KMP1'))
$writer.Write([int32]1)
$writer.Write([int32]$rawBytes.Length)
$writer.Write([int32]$compressedBytes.Length)
$writer.Write($compressedBytes)
$writer.Flush()
$payloadArchive = Join-Path $out 'payload.bin'
[System.IO.File]::WriteAllBytes($payloadArchive, $archive.ToArray())
$writer.Dispose()
$archive.Dispose()
[System.Array]::Clear($rawBytes, 0, $rawBytes.Length)

$music = $null
if ($env:TA_LOGIN_MUSIC -and (Test-Path -LiteralPath $env:TA_LOGIN_MUSIC)) {
    $music = (Resolve-Path -LiteralPath $env:TA_LOGIN_MUSIC).Path
} else {
    $defaultMusic = Join-Path $env:USERPROFILE 'Pictures\12月29日 (2).mp3'
    if (Test-Path -LiteralPath $defaultMusic) { $music = $defaultMusic }
}
$outExe = Join-Path $out 'TarkovOfflineLabLauncher.exe'

$extraResources = @()
if ($music) { $extraResources += "/resource:$music,login_music.mp3" }
else { Write-Warning 'login music not found (set TA_LOGIN_MUSIC to enable); building without login_music.mp3' }
if (Test-Path -LiteralPath $legacyZip) { $extraResources += "/resource:$legacyZip,KingLauncher.legacy_payload.zip" }
else { Write-Warning 'legacy_payload.zip not found; legacy payload mode will be unavailable' }

try {
    & $csc '/nologo' '/target:winexe' '/platform:x64' '/optimize+' '/debug:pdbonly' '/codepage:65001' `
      '/reference:System.dll' '/reference:System.Core.dll' '/reference:System.Drawing.dll' `
      '/reference:System.Windows.Forms.dll' '/reference:System.IO.Compression.dll' `
      "/win32manifest:$manifest" "/win32icon:$icon" "/resource:$artwork,zlyq_isnet.png" `
      "/resource:$rightArtwork,right_meme.png" `
      "/resource:$icon,app.ico" "/resource:$payloadArchive,payload.bin" `
      $extraResources `
      "/out:$outExe" $source $memorySource $legacySource
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
finally {
    if (Test-Path -LiteralPath $payloadArchive) { Remove-Item -LiteralPath $payloadArchive -Force }
}

# Legacy image copies remain for the older side-by-side launcher layout; the
# single-EXE embeds the same images and does not load these files.
Copy-Item (Join-Path $PSScriptRoot 'assets\hero.png') (Join-Path $out 'hero.png') -Force
Copy-Item (Join-Path $PSScriptRoot 'assets\character.png') (Join-Path $out 'character.png') -Force
Copy-Item $artwork (Join-Path $out 'zlyq_isnet.png') -Force
Copy-Item $rightArtwork (Join-Path $out 'right_meme.png') -Force
Copy-Item $icon (Join-Path $out 'app.ico') -Force
Write-Host "Built $outExe (embedded $($entries.Count) runtime files)"
