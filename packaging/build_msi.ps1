param(
    [Parameter(Mandatory = $true)]
    [string]$BuildDir,

    [Parameter(Mandatory = $false)]
    [string]$Version = "0.1.0-beta.1",

    [Parameter(Mandatory = $true)]
    [string]$OutDir
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$ResolvedBuildDir = (Resolve-Path $BuildDir).Path

if (-not (Test-Path $OutDir)) {
    New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
}
$ResolvedOutDir = (Resolve-Path $OutDir).Path

$WxsPath = Join-Path $PSScriptRoot "winxnu.wxs"
$OutMsi = Join-Path $ResolvedOutDir "WinXNU-$Version-x64.msi"

Write-Host "Building MSI: $OutMsi"
& wix build $WxsPath `
    -ext WixToolset.UI.wixext `
    -arch x64 `
    -d "RepoRoot=$RepoRoot" `
    -d "BuildDir=$ResolvedBuildDir" `
    -d "ProductVersion=$Version" `
    -o $OutMsi

if ($LASTEXITCODE -ne 0) {
    throw "wix build failed with exit code $LASTEXITCODE"
}

Write-Host "Successfully built $OutMsi"
