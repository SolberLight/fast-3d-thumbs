<#
  package.ps1 — builds the release zip: dist\fast3dthumbs-<version>.zip
  Run build.cmd first. Machine-specific files (previous_handlers.json, backup_*.reg) are never included.
#>
param([Parameter(Mandatory = $true)][string]$Version)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
foreach ($f in 'fast3dthumbs.dll', 'refresh.exe', 'bench.exe') { if (-not (Test-Path "$root\$f")) { throw "$f missing - run build.cmd first" } }
$dist = Join-Path $root 'dist'
$stage = Join-Path $dist 'fast3dthumbs'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force "$stage\src" | Out-Null
Copy-Item "$root\fast3dthumbs.dll", "$root\refresh.exe", "$root\bench.exe", "$root\fast3dthumbs.ps1", "$root\install.cmd", "$root\uninstall.cmd", "$root\refresh.cmd", "$root\README.md", "$root\build.cmd" $stage
Copy-Item "$root\src\*" "$stage\src"
$zip = Join-Path $dist "fast3dthumbs-$Version.zip"
if (Test-Path $zip) { Remove-Item $zip }
# Build entries by hand: Compress-Archive in Windows PowerShell 5.1 writes '\' separators, which breaks non-Windows unzip.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::Open($zip, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    Get-ChildItem $stage -Recurse -File | ForEach-Object {
        $entry = 'fast3dthumbs/' + $_.FullName.Substring($stage.Length + 1).Replace('\', '/')
        [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $_.FullName, $entry, [System.IO.Compression.CompressionLevel]::Optimal)
    }
} finally { $archive.Dispose() }
Remove-Item -Recurse -Force $stage
Get-Item $zip | Select-Object FullName, @{ n = 'KB'; e = { [math]::Round($_.Length / 1KB) } }
