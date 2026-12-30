param([string]$OldDir = '')
$ErrorActionPreference = 'Stop'
if (-not $OldDir) { $OldDir = Join-Path $PSScriptRoot '..\..\仅运行需要文件' }
$csc = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $csc)) { throw "csc.exe not found: $csc" }
$icon = Join-Path $OldDir 'assets\app.ico'
$artwork = Join-Path $OldDir 'assets\zlyq_isnet.png'
$rightArtwork = Join-Path $OldDir 'assets\right_meme.png'
$music = Join-Path $env:USERPROFILE ('Pictures\' + ('12' + [char]0x6708 + '29' + [char]0x65E5 + ' (2).mp3'))
if (-not (Test-Path -LiteralPath $music)) { throw "login music not found: $music" }
$outExe = Join-Path $OldDir 'TarkovOfflineLabLauncher.exe'
& $csc '/nologo' '/target:winexe' '/platform:x64' '/optimize+' '/codepage:65001' '/reference:System.dll' '/reference:System.Core.dll' '/reference:System.Drawing.dll' '/reference:System.Windows.Forms.dll' "/win32manifest:$PSScriptRoot\app.manifest" "/win32icon:$icon" "/resource:$artwork,zlyq_isnet.png" "/resource:$rightArtwork,right_meme.png" "/resource:$music,login_music.mp3" "/resource:$icon,app.ico" "/out:$outExe" (Join-Path $PSScriptRoot 'OfflineLauncher.cs')
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host "Built $outExe"
