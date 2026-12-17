$ErrorActionPreference = "Stop"

Set-Location $PSScriptRoot

$compiler = (Get-Command g++ -ErrorAction SilentlyContinue).Source
if (-not $compiler) {
    $packageRoot = Join-Path $env:LOCALAPPDATA "Microsoft\WinGet\Packages"
    $package = Get-ChildItem $packageRoot -Directory `
        -Filter "BrechtSanders.WinLibs.POSIX.UCRT*" |
        Select-Object -First 1
    if ($package) {
        $candidate = Join-Path $package.FullName "mingw64\bin\g++.exe"
        if (Test-Path $candidate) { $compiler = $candidate }
    }
}
if (-not $compiler) {
    throw "g++ not found. Install MinGW-w64 or add g++ to PATH."
}

$root = ".."
$tinyGps = Join-Path $root ".pio\libdeps\seeed-xiao-afruitnrf52-nrf52840-sense\TinyGPSPlus\src"
if (-not (Test-Path (Join-Path $tinyGps "TinyGPS++.h"))) {
    throw "TinyGPSPlus dependency missing; run pio run from the repository root first."
}

if (-not (Test-Path "build")) {
    New-Item -ItemType Directory "build" | Out-Null
}

$sources = @(
    "tests\AltitudeReplay.cpp",
    "$root\src\Fusion\Fusion.cpp",
    "$root\src\Fusion\AltitudeFusion.cpp",
    "$root\src\Fusion\FitnessFusion.cpp",
    "stubs\Arduino.cpp"
)
$flags = @(
    "-std=gnu++17",
    "-DARDUINO=10800",
    "-Wall",
    "-Wextra",
    "-Wno-unused-parameter",
    "-Istubs",
    "-Ihost",
    "-I$root\src",
    "-I$tinyGps"
)

Write-Host "Building offline altitude replay..."
& $compiler $flags $sources "-o" "build\AltitudeReplay.exe"
if ($LASTEXITCODE -ne 0) {
    throw "Altitude replay build failed with exit code $LASTEXITCODE."
}
