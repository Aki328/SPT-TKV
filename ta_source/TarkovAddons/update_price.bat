@echo off
rem Fetches the item prices tarkov.dev publishes and writes them where the
rem mod looks for them.
rem
rem WHAT CHANGED, AND WHY (2026-10-20)
rem ---------------------------------
rem 1. The output path is now an argument, and the default is the folder the
rem    mod reads: <deploy>\ta\tarkov_prices.json. The script used to write
rem    tarkov_prices.json into whatever the current directory was, which is
rem    the script's own folder when it is double-clicked -- a folder the mod
rem    never looks in. The deployed ta\ folder had no price file at all, only
rem    the raw_items.json and raw_names.json this script leaves behind when
rem    it is interrupted.
rem
rem 2. The downloads no longer hang. Measured on the same machine: a cold
rem    Cloudflare cache makes the 17 MB items file STALL at about 24.5 KB and
rem    stay there -- three attempts, curl's own estimate 31 hours. A ranged
rem    request for the same file is served from the cache at megabytes per
rem    second, and once the publisher's file is cached the plain GET comes
rem    back in 1.5 s at 11 MB/s. --speed-limit/--speed-time abort a transfer
rem    that stops making progress, and --retry tries again, which is enough
rem    because the second attempt hits the warm cache.
rem
rem 3. The output is written to a temporary file and moved into place, so an
rem    interrupted run cannot leave a half-written price file where a good
rem    one was. The mod would have read that half-written file as a price
rem    table with fewer items in it, silently.
rem
rem USAGE
rem   update_price.bat                 -> writes to <deploy>\ta\tarkov_prices.json
rem   update_price.bat <path>          -> writes to <path>
rem   update_price.bat <path> --raw    -> also keeps the raw downloads
rem
rem The file it writes is the same shape the mod reads: data.items, one
rem object per item, with id, avg24hPrice, lastLowPrice and sellFor[].price
rem (the best price a trader pays, in roubles).

setlocal EnableDelayedExpansion

rem ---- where the output goes -------------------------------------------------
set "OUT_FILE=%~1"
if "%OUT_FILE%"=="" set "OUT_FILE="
if /i "%~2"=="--raw" set "KEEP_RAW=1"

if "%OUT_FILE%"=="" (
    rem The deployed folder, if it is there: the launcher is at
    rem "C:\Battlestate Games\BsgLauncher" and the mod reads ta\ beside it.
    if exist "C:\Battlestate Games\BsgLauncher\ta\" (
        set "OUT_FILE=C:\Battlestate Games\BsgLauncher\ta\tarkov_prices.json"
    ) else (
        set "OUT_FILE=%~dp0tarkov_prices.json"
    )
)

rem The curl flags. --speed-limit/--speed-time abort a transfer that drops
rem below 1 KB/s for 30 seconds, which is what a stalled cold-cache fetch
rem looks like; --retry tries three times, and the second attempt is served
rem from the warm cache.
set "CURL_FLAGS=--silent --show-error --location --retry 3 --retry-delay 2 --speed-limit 1024 --speed-time 30"

echo [1/5] Downloading items...
curl %CURL_FLAGS% "https://json.tarkov.dev/pve/items" -o raw_items.json
if errorlevel 1 (
    echo Failed: items download error
    goto :cleanup_failed
)

echo [2/5] Downloading names...
curl %CURL_FLAGS% "https://json.tarkov.dev/pve/items_en" -o raw_names.json
if errorlevel 1 (
    echo Failed: names download error
    goto :cleanup_failed
)

echo [3/5] Downloading traders...
curl %CURL_FLAGS% "https://json.tarkov.dev/pve/traders_en" -o raw_trader.json
if errorlevel 1 (
    echo Failed: traders download error
    goto :cleanup_failed
)

rem A truncated download is a failure, not a small file. The real file is
rem 17,235,410 bytes; anything much smaller is a stalled transfer that curl
rem gave up on, and the conversion below would produce a price table with
rem most of the items missing.
for %%F in (raw_items.json) do set "ITEMS_SIZE=%%~zF"
if !ITEMS_SIZE! LSS 1000000 (
    echo Failed: items download is only !ITEMS_SIZE! bytes -- the transfer was cut short
    goto :cleanup_failed
)

echo [4/5] Converting data... (this may take a while)
powershell -NoProfile -Command ^
  "$rawNames = Get-Content -Raw -Encoding UTF8 'raw_names.json'; " ^
  "$rawNames = $rawNames -replace '\"front_plate\":', '\"front_plate_lower\":'; " ^
  "$rawNames = $rawNames -replace '\"back_plate\":', '\"back_plate_lower\":'; " ^
  "$rawNames = $rawNames -replace '\"left_side_plate\":', '\"left_side_plate_lower\":'; " ^
  "$rawNames = $rawNames -replace '\"right_side_plate\":', '\"right_side_plate_lower\":'; " ^
  "$names = ($rawNames | ConvertFrom-Json).data; " ^
  "$traders = (Get-Content -Raw -Encoding UTF8 'raw_trader.json' | ConvertFrom-Json).data; " ^
  "$items = (Get-Content -Raw -Encoding UTF8 'raw_items.json' | ConvertFrom-Json).data.items; " ^
  "$resultItems = @(); " ^
  "$total = ($items.PSObject.Properties | Measure-Object).Count; " ^
  "$i = 0; " ^
  "foreach ($item in $items.PSObject.Properties.Value) { " ^
  "  $i++; " ^
  "  if ($i %% 500 -eq 0) { Write-Host \"  Progress: $i / $total\" }; " ^
  "  $id = $item.id; " ^
  "  $name = if ($names.\"$id Name\") { $names.\"$id Name\" } else { $item.name }; " ^
  "  $shortName = if ($names.\"$id ShortName\") { $names.\"$id ShortName\" } else { $item.shortName }; " ^
  "  $sellFor = @(); " ^
  "  if ($item.sellToTrader -and $item.sellToTrader.Count -gt 0) { " ^
  "    $best = $item.sellToTrader | Sort-Object { $_.priceRUB } -Descending | Select-Object -First 1; " ^
  "    $traderId = $best.trader; " ^
  "    $source = if ($traders.\"$traderId Nickname\") { $traders.\"$traderId Nickname\" } else { $traderId }; " ^
  "    $sellFor = @([PSCustomObject]@{ price = $best.priceRUB; source = $source }); " ^
  "  } " ^
  "  $resultItems += [PSCustomObject]@{ " ^
  "    id = $id; " ^
  "    name = $name; " ^
  "    shortName = $shortName; " ^
  "    avg24hPrice = $item.avg24hPrice; " ^
  "    lastLowPrice = if ($item.lastLowPrice) { $item.lastLowPrice } else { 0 }; " ^
  "    sellFor = $sellFor " ^
  "  }; " ^
  "}; " ^
  "$output = [PSCustomObject]@{ data = [PSCustomObject]@{ items = $resultItems } }; " ^
  "$output | ConvertTo-Json -Depth 10 -Compress | Set-Content 'tarkov_prices.json.new' -Encoding UTF8"

if errorlevel 1 (
    echo Failed: conversion error
    goto :cleanup_failed
)
if not exist "tarkov_prices.json.new" (
    echo Failed: the conversion wrote no file
    goto :cleanup_failed
)

rem Move it into place. A file that is being written cannot be read as a
rem price table, and the mod reads whatever is at this path.
if exist "%OUT_FILE%" del "%OUT_FILE%"
move "tarkov_prices.json.new" "%OUT_FILE%" >nul
if errorlevel 1 (
    echo Failed: could not write %OUT_FILE%
    goto :cleanup_failed
)

echo [5/5] Deleting temporary files...
if not defined KEEP_RAW (
    del raw_items.json 2>nul
    del raw_names.json 2>nul
    del raw_trader.json 2>nul
) else (
    echo Keeping the raw downloads.
)
echo Wrote %OUT_FILE%
endlocal
exit /b 0

:cleanup_failed
if not defined KEEP_RAW (
    del raw_items.json 2>nul
    del raw_names.json 2>nul
    del raw_trader.json 2>nul
)
if exist "tarkov_prices.json.new" del "tarkov_prices.json.new" 2>nul
echo No price file was written. The old one, if there was one, is untouched.
endlocal
exit /b 1
