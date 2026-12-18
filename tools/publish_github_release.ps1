# GitHub CLI handles authentication. Release assets stay outside Git history.
param(
    [Parameter(Mandatory = $true)][string]$Tag,
    [Parameter(Mandatory = $true)][string]$ReleaseNotesPath,
    [Parameter(Mandatory = $true)][string[]]$AssetPaths,
    [string]$Owner = 'elma-iot',
    [string]$Repository = 'JC4880P443C_I_W',
    [string]$TargetCommitish = 'main',
    [string]$ReleaseName = $Tag,
    [switch]$UpdateExisting
)

$ErrorActionPreference = 'Stop'
$repo = "$Owner/$Repository"
foreach ($path in @($ReleaseNotesPath) + $AssetPaths) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -le 0) {
        throw "Missing or empty release file '$path'."
    }
}

if ($UpdateExisting) {
    gh release upload $Tag --repo $repo --clobber @AssetPaths
    if ($LASTEXITCODE -ne 0) { throw "Asset update failed for $repo $Tag." }
    gh release edit $Tag --repo $repo --title $ReleaseName --notes-file $ReleaseNotesPath
} else {
    gh release create $Tag --repo $repo --target $TargetCommitish --title $ReleaseName --notes-file $ReleaseNotesPath @AssetPaths
}
if ($LASTEXITCODE -ne 0) { throw "Release publishing failed for $repo $Tag." }
