$ErrorActionPreference = 'Stop'

$cmd  = if ($args.Count -gt 0) { [string]$args[0] } else { '' }
$rest = if ($args.Count -gt 1) { @($args[1..($args.Count - 1)]) } else { @() }

function Show-Usage([switch]$Stderr) {
    $text = @'
Usage: .\dd.ps1 <command> [args...]   (or: dd <command> [args...])

Commands:
  build         Configure and build Debug and Release
  debug         Configure and build Debug
  release       Configure and build Release
  test          Build and run CTest for Debug and Release
  test-debug    Build and run CTest for Debug
  test-release  Build and run CTest for Release
  run [app]     Build Release and launch iw30 (or iw10/iw20/iw22/iw23)
  test-app [id] Build Debug and Release and run one app's CTest label (default iw30)
  check-help    Validate help links and strictly rebuild exe/ImageWalker.chm
  package       Run tools/package-release.ps1 with any extra args
  publish       Run tools/publish-release.ps1 with any extra args
  ide           Generate the Visual Studio solution (preset vs)
  clean         Remove Windows build directories
  fmt           Run clang-format on repo sources
  env           Import the MSVC compiler environment into this shell
  help          Show this help
'@
    if ($Stderr) { [Console]::Error.WriteLine($text) } else { Write-Host $text }
}

if (-not $cmd -or $cmd -in @('help', '-h', '--help', '/?')) {
    Show-Usage
    exit 0
}

function Enter-Msvc {
    if ($env:VSCMD_VER -and (Get-Command cl.exe -ErrorAction SilentlyContinue)) { return }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio installer (vswhere.exe) not found.' }
    $arch = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'arm64' } else { 'x64' }
    $reqs = if ($arch -eq 'arm64') { @('Microsoft.VisualStudio.Component.VC.Tools.ARM64', 'Microsoft.VisualStudio.Component.VC.ATL') } else { @('Microsoft.VisualStudio.Component.VC.Tools.x86.x64', 'Microsoft.VisualStudio.Component.VC.ATL') }
    $vsArgs = @('-latest', '-products', '*')
    foreach ($r in $reqs) { $vsArgs += @('-requires', $r) }
    $vsArgs += @('-property', 'installationPath')
    $vs   = @(& $vswhere @vsArgs) | Select-Object -First 1
    if (-not $vs) { throw 'Visual Studio with required C++ build tools not found.' }
    $env:VSCMD_VER = $null
    $env:VSCMD_ARG_TGT_ARCH = $null
    $env:VSCMD_ARG_HOST_ARCH = $null
    $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvarsall.bat'
    & $env:ComSpec /d /s /c "`"$vcvars`" $arch >nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') {
            [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
        }
    }
    foreach ($tool in @('cl.exe', 'link.exe', 'rc.exe')) {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            throw "MSVC environment incomplete: $tool not found after vcvarsall.bat."
        }
    }
}

if ($cmd -eq 'env') {
    Enter-Msvc
    return
}

function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

function Build-Config([string]$Preset, [string[]]$Extra) {
    Enter-Msvc
    Invoke-Checked cmake @('--preset', $Preset)
    Invoke-Checked cmake (@('--build', '--preset', $Preset) + $Extra)
}

function Test-Config([string]$BuildPreset, [string]$TestPreset, [string[]]$Extra) {
    Build-Config $BuildPreset @()
    Invoke-Checked ctest (@('--preset', $TestPreset) + $Extra)
}

Push-Location $PSScriptRoot
try {
    switch ($cmd) {
        'build'        { Build-Config 'x64-debug' $rest; Build-Config 'x64-release' $rest }
        'debug'        { Build-Config 'x64-debug' $rest }
        'release'      { Build-Config 'x64-release' $rest }
        'test'         { Test-Config 'x64-debug' 'x64-debug' $rest; Test-Config 'x64-release' 'x64-release' $rest }
        'test-debug'   { Test-Config 'x64-debug' 'x64-debug' $rest }
        'test-release' { Test-Config 'x64-release' 'x64-release' $rest }
        'run'          {
            $app = 'iw30'; $appArgs = $rest
            $map = @{ iw10 = 'imagewalker10.exe'; iw20 = 'imagewalker20.exe'; iw22 = 'imagewalker22.exe'; iw23 = 'imagewalker23.exe'; iw30 = 'imagewalker30.exe' }
            if ($rest.Count -gt 0 -and $map.ContainsKey($rest[0])) { $app = $rest[0]; $appArgs = @($rest | Select-Object -Skip 1) }
            Build-Config 'x64-release' @()
            Invoke-Checked (Join-Path $PSScriptRoot ('exe\' + $map[$app])) $appArgs
        }
        'test-app'     {
            $app = 'iw30'; $extra = $rest
            if ($rest.Count -gt 0 -and $rest[0] -in @('iw10', 'iw20', 'iw22', 'iw23', 'iw30')) { $app = $rest[0]; $extra = @($rest | Select-Object -Skip 1) }
            Test-Config 'x64-debug' 'x64-debug' (@('-L', $app) + $extra)
            Test-Config 'x64-release' 'x64-release' (@('-L', $app) + $extra)
        }
        'check-help'   {
            Enter-Msvc
            Invoke-Checked cmake @('--preset', 'x64-release')
            Invoke-Checked cmake @('--build', '--preset', 'x64-release', '--target', 'iw_check_help')
        }
        'package'      { Invoke-Checked pwsh (@('-NoProfile', '-File', (Join-Path $PSScriptRoot 'tools\package-release.ps1')) + $rest) }
        'publish'      { Invoke-Checked pwsh (@('-NoProfile', '-File', (Join-Path $PSScriptRoot 'tools\publish-release.ps1')) + $rest) }
        'ide'          { Invoke-Checked cmake @('--preset', 'vs') }
        'clean'        { Remove-Item -Recurse -Force -ErrorAction SilentlyContinue build\x64-debug, build\x64-release }
        'fmt'          {
            $cf = Get-Command clang-format -ErrorAction SilentlyContinue
            if (-not $cf) { throw 'clang-format not found on PATH.' }
            $files = Get-ChildItem src30 -Recurse -File -ErrorAction SilentlyContinue |
                Where-Object { $_.Extension -in @('.h', '.hpp', '.c', '.cpp', '.mm') } |
                Select-Object -ExpandProperty FullName
            if ($files) { Invoke-Checked $cf.Source (@('-i') + $files) }
        }
        default {
            [Console]::Error.WriteLine("Unknown command: $cmd`n")
            Show-Usage -Stderr
            exit 2
        }
    }
}
finally {
    Pop-Location
}
