# Run from an ESP-IDF PowerShell environment after building both targets.
param(
    [string]$WorkspaceRoot = (Split-Path -Parent $PSScriptRoot),
    [string]$P4BuildDir,
    [string]$C6BuildDir,
    [switch]$P4Only,
    [switch]$Describe
)

$ErrorActionPreference = 'Stop'
$workspace = (Resolve-Path -LiteralPath $WorkspaceRoot).Path
$cmake = Get-Content -LiteralPath (Join-Path $workspace 'CMakeLists.txt') -Raw
if ($cmake -notmatch '(?im)^\s*project\(\s*(\w+)\s+VERSION\s+(\d+\.\d+\.\d+)\s*\)') {
    throw 'Cannot determine the project name and version from CMakeLists.txt.'
}
$project = $Matches[1]
$version = $Matches[2]
$tag = "v$version"
$releaseDir = Join-Path $workspace "release/$tag"
$p4Ota = Join-Path $releaseDir "$($project)_$($tag)_ota.bin"
$p4Zip = Join-Path $releaseDir "$($project)_$($tag)_full_flash.zip"
$c6Merged = Join-Path $releaseDir "$($project)_C6_$($tag)_merged.bin"
$c6Zip = Join-Path $releaseDir "$($project)_C6_$($tag)_full_flash.zip"
$assets = @($p4Ota, $p4Zip)
if (-not $P4Only) { $assets += @($c6Merged, $c6Zip) }

# The publisher reads exactly the same paths without repackaging a build.
if ($Describe) {
    return [pscustomobject]@{
        Version = $version
        Tag = $tag
        ReleaseDirectory = $releaseDir
        ReleaseNotesPath = Join-Path $releaseDir "RELEASE_NOTES_$tag.md"
        AssetPaths = $assets
    }
}

function Get-FlashFiles {
    param([string]$BuildDir, [string]$Chip)
    $description = Get-Content -LiteralPath (Join-Path $BuildDir 'project_description.json') -Raw | ConvertFrom-Json
    if ($description.target -ne $Chip) {
        throw "Expected target $Chip in $BuildDir."
    }
    if ($Chip -eq 'esp32p4' -and ($description.app_bin -ne "$project.bin" -or $description.project_version -ne $version)) {
        throw "Rebuild $project $version before packaging."
    }

    # Only include the images used by this build. Never include the entire build directory.
    $files = @('flash_args')
    foreach ($line in Get-Content -LiteralPath (Join-Path $BuildDir 'flash_args')) {
        $line = $line.Trim()
        if (!$line -or $line.StartsWith('--')) { continue }
        if ($line -notmatch '^0x[0-9a-f]+\s+((?:[\w-]+/)*[\w-]+\.bin)$') {
            throw "Unexpected $Chip flash_args line '$line'."
        }
        $files += $Matches[1]
    }
    foreach ($required in @($description.app_bin, 'bootloader/bootloader.bin', 'partition_table/partition-table.bin')) {
        if ($files -notcontains $required) { throw "Missing $required in $Chip flash_args." }
    }
    foreach ($file in $files) {
        if ((Get-Item -LiteralPath (Join-Path $BuildDir $file)).Length -le 0) {
            throw "Missing or empty $Chip build output '$file'."
        }
    }
    return $files
}

function New-FlashArchive {
    param([string]$BuildDir, [string[]]$Files, [string]$Destination)
    $stream = [IO.File]::Create($Destination)
    try {
        $zip = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($file in $Files) {
                [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, (Join-Path $BuildDir $file), $file) | Out-Null
            }
        } finally { $zip.Dispose() }
    } finally { $stream.Dispose() }
}

Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
if (!$P4BuildDir) { $P4BuildDir = Join-Path $workspace 'build' }
$p4Files = Get-FlashFiles $P4BuildDir 'esp32p4'
if (-not $P4Only) {
    if (!$C6BuildDir) { $C6BuildDir = Join-Path $workspace 'coprocessor_c6/build' }
    $c6Files = Get-FlashFiles $C6BuildDir 'esp32c6'
}

New-Item -ItemType Directory -Force -Path $releaseDir | Out-Null
if (-not $P4Only) {
    # Use the offsets, flash parameters and bootloader selected by ESP-IDF.
    Push-Location -LiteralPath $C6BuildDir
    try {
        python -m esptool --chip esp32c6 merge_bin -o $c6Merged '@flash_args'
        if ($LASTEXITCODE -ne 0) { throw 'C6 image merge failed.' }
    } finally { Pop-Location }
    New-FlashArchive $C6BuildDir $c6Files $c6Zip
}
Copy-Item -LiteralPath (Join-Path $P4BuildDir "$project.bin") -Destination $p4Ota -Force
New-FlashArchive $P4BuildDir $p4Files $p4Zip

Get-FileHash -Algorithm SHA256 -LiteralPath $assets | Format-Table -AutoSize
