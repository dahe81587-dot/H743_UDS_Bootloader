param(
  [string]$Python = 'python',
  [string]$PyInstallerPath = ''
)

$ErrorActionPreference = 'Stop'
$toolRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$stamp = Get-Date -Format 'yyyyMMddTHHmmss'
$buildRoot = Join-Path $toolRoot "build/release_$stamp"
$guiDist = Join-Path $buildRoot 'gui-dist'
$cliDist = Join-Path $buildRoot 'cli-dist'
$specRoot = Join-Path $buildRoot 'spec'
$releaseRoot = Join-Path $toolRoot "dist/H743Flasher_win-x64_$stamp"
$oldPythonPath = $env:PYTHONPATH

if ($PyInstallerPath) {
  $resolvedTools = (Resolve-Path -LiteralPath $PyInstallerPath).Path
  $env:PYTHONPATH = if ($oldPythonPath) { "$resolvedTools;$oldPythonPath" } else { $resolvedTools }
}

try {
  New-Item -ItemType Directory -Path $buildRoot, $specRoot, (Join-Path $toolRoot 'dist') -Force | Out-Null
  & $Python -m PyInstaller --version
  if ($LASTEXITCODE -ne 0) { throw 'PyInstaller 未安装在指定的构建 Python 环境中。' }

  & $Python -m PyInstaller --noconfirm --onedir --console --name H743FlasherCLI `
    --distpath $cliDist --workpath (Join-Path $buildRoot 'cli-work') --specpath $specRoot `
    (Join-Path $toolRoot 'uds_flasher.py')
  if ($LASTEXITCODE -ne 0) { throw 'CLI EXE 构建失败。' }

  & $Python -m PyInstaller --noconfirm --onedir --windowed --name H743Flasher `
    --distpath $guiDist --workpath (Join-Path $buildRoot 'gui-work') --specpath $specRoot `
    (Join-Path $toolRoot 'uds_flasher_gui.py')
  if ($LASTEXITCODE -ne 0) { throw 'GUI EXE 构建失败。' }

  Copy-Item -LiteralPath (Join-Path $guiDist 'H743Flasher') -Destination $releaseRoot -Recurse
  Copy-Item -LiteralPath (Join-Path $cliDist 'H743FlasherCLI') -Destination (Join-Path $releaseRoot 'cli') -Recurse
  New-Item -ItemType Directory -Path (Join-Path $releaseRoot 'config'), (Join-Path $releaseRoot 'vendor') | Out-Null
  Copy-Item -LiteralPath (Join-Path $toolRoot 'config/usbcan2.json') -Destination (Join-Path $releaseRoot 'config/usbcan2.json')
  Copy-Item -LiteralPath (Join-Path $toolRoot 'vendor/ControlCANx64') -Destination (Join-Path $releaseRoot 'vendor/ControlCANx64') -Recurse
  Copy-Item -LiteralPath (Join-Path $toolRoot 'PORTABLE_README.md') -Destination (Join-Path $releaseRoot '使用说明.md')

  $manifest = foreach ($file in (Get-ChildItem -LiteralPath $releaseRoot -Recurse -File | Sort-Object FullName)) {
    $relative = [System.IO.Path]::GetRelativePath($releaseRoot, $file.FullName)
    '{0}  {1}' -f (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), $relative
  }
  $manifest | Set-Content -LiteralPath (Join-Path $releaseRoot 'SHA256SUMS.txt') -Encoding utf8

  $archive = "$releaseRoot.zip"
  Compress-Archive -LiteralPath $releaseRoot -DestinationPath $archive -CompressionLevel Optimal
  Write-Output "RELEASE_DIR=$releaseRoot"
  Write-Output "RELEASE_ZIP=$archive"
  Write-Output "ZIP_SHA256=$((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash)"
  & (Join-Path $toolRoot 'verify_release.ps1') -Archive $archive
}
finally {
  $env:PYTHONPATH = $oldPythonPath
}
