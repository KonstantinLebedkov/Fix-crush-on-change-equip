param(
    [Parameter(Mandatory = $true)][string]$DependencyPrefix,
    [string]$CMake = 'cmake',
    [string]$Generator = 'Visual Studio 18 2026'
)
$ErrorActionPreference = 'Stop'
& $CMake -S $PSScriptRoot -B (Join-Path $PSScriptRoot 'build-native') -G $Generator -A x64 "-DCMAKE_PREFIX_PATH=$DependencyPrefix"
if ($LASTEXITCODE) { throw "Configure failed: $LASTEXITCODE" }
& $CMake --build (Join-Path $PSScriptRoot 'build-native') --config Release --parallel 1 -- /nodeReuse:false
if ($LASTEXITCODE) { throw "Build failed: $LASTEXITCODE" }
& ctest --test-dir (Join-Path $PSScriptRoot 'build-native') -C Release --output-on-failure
if ($LASTEXITCODE) { throw "Tests failed: $LASTEXITCODE" }