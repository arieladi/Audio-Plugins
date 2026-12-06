param(
    [ValidateSet('Debug','Release')][string]$Configuration = 'Release',
    [string]$JuceDir = '',
    [ValidateRange(1,16)][int]$Jobs = 2,
    [switch]$NoTests
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$command = Get-Command cmake -ErrorAction SilentlyContinue
$cmake = if ($command) { $command.Source } else { $null }
if (-not $cmake) {
    $locator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (Test-Path -LiteralPath $locator) {
        $installation = & $locator -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($installation) {
            $cmake = Join-Path $installation 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
        }
    }
}
if (-not $cmake -or -not (Test-Path -LiteralPath $cmake)) { throw 'Install CMake and the Visual Studio 2022 C++ workload.' }
$build = Join-Path $root 'build-q-juce9'
$testing = if ($NoTests) { 'OFF' } else { 'ON' }
$configure = @('-S', $root, '-B', $build, '-G', 'Visual Studio 17 2022', '-A', 'x64', "-DBUILD_TESTING=$testing", '-DADI_BUILD_STILL=OFF', '-DADI_BUILD_Q=ON', '-DADI_BUILD_L=OFF', '-DADI_BUILD_CLIP=OFF')
if ($JuceDir) { $configure += ('-DADI_JUCE_DIR=' + [IO.Path]::GetFullPath($JuceDir)) }
& $cmake @configure
if ($LASTEXITCODE -ne 0) { throw 'Configure failed.' }
$targets = @('ADIQ_VST3', 'ADIQ_CLAP', 'ADIQ_Standalone')
if (-not $NoTests) { $targets += 'ADIQTests' }
& $cmake --build $build --config $Configuration --target @targets --parallel $Jobs
if ($LASTEXITCODE -ne 0) { throw 'ADI-Q build failed.' }
if (-not $NoTests) {
    $ctest = Join-Path (Split-Path $cmake) 'ctest.exe'
    & $ctest --test-dir $build -C $Configuration -R '^ADIQTests$' --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw 'ADI-Q self-contained checks failed.' }
}
