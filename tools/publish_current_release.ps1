param(
    [string]$WorkspaceRoot = (Split-Path -Parent $PSScriptRoot),
    [string]$ReleaseNotesPath,
    [switch]$ValidateOnly,
    [switch]$P4Only,
    [switch]$UpdateExisting,
    [string]$Owner = 'elma-iot',
    [string]$Repository = 'JC4880P443C_I_W',
    [string]$TargetCommitish = 'main'
)

$ErrorActionPreference = 'Stop'
$release = & (Join-Path $PSScriptRoot 'package_current_release.ps1') -WorkspaceRoot $WorkspaceRoot -P4Only:$P4Only -Describe
if (!$ReleaseNotesPath) { $ReleaseNotesPath = $release.ReleaseNotesPath }
$missing = foreach ($path in @($ReleaseNotesPath) + $release.AssetPaths) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -le 0) {
        $path
    }
}
if ($missing) {
    throw "Missing or empty release files for $($release.Tag): $($missing -join ', ')"
}
if ($ValidateOnly) {
    $release.ReleaseNotesPath = $ReleaseNotesPath
    $release | Format-List
    Get-FileHash -Algorithm SHA256 -LiteralPath $release.AssetPaths | Format-Table -AutoSize
    return
}

$publishParams = @{
    Tag = $release.Tag
    ReleaseNotesPath = $ReleaseNotesPath
    AssetPaths = $release.AssetPaths
    Owner = $Owner
    Repository = $Repository
    TargetCommitish = $TargetCommitish
    UpdateExisting = $UpdateExisting
}
& (Join-Path $PSScriptRoot 'publish_github_release.ps1') @publishParams
