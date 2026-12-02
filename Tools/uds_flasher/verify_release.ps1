param([Parameter(Mandatory = $true)][string]$Archive)

$ErrorActionPreference = 'Stop'
$toolRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$archivePath = (Resolve-Path -LiteralPath $Archive).Path
$smokeRoot = Join-Path $toolRoot 'build/release-smoke'
$smokeDir = Join-Path $smokeRoot ('copy with spaces_' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $smokeDir -Force | Out-Null

try {
  Expand-Archive -LiteralPath $archivePath -DestinationPath $smokeDir
  $packages = @(Get-ChildItem -LiteralPath $smokeDir -Directory)
  if ($packages.Count -ne 1) { throw 'ZIP 必须只包含一个发行文件夹。' }
  $package = $packages[0].FullName
  $gui = Join-Path $package 'H743Flasher.exe'
  $cli = Join-Path $package 'cli/H743FlasherCLI.exe'
  if (-not (Test-Path -LiteralPath $gui) -or -not (Test-Path -LiteralPath $cli)) {
    throw '发行包缺少 GUI 或 CLI EXE。'
  }

  $lines = Get-Content -LiteralPath (Join-Path $package 'SHA256SUMS.txt')
  foreach ($line in $lines) {
    if ($line -notmatch '^([0-9a-f]{64})  (.+)$') { throw "SHA256 清单格式错误：$line" }
    $expected = $Matches[1]
    $file = Join-Path $package $Matches[2]
    if (-not (Test-Path -LiteralPath $file)) { throw "发行包缺少文件：$file" }
    $actual = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $expected) { throw "发行包文件摘要不匹配：$file" }
  }

  $null = & $cli doctor
  if ($LASTEXITCODE -ne 0) { throw '移动位置后 CLI doctor 失败。' }
  $process = Start-Process -FilePath $gui -ArgumentList '--self-test' -WindowStyle Hidden -Wait -PassThru
  if ($process.ExitCode -ne 0) { throw "移动位置后 GUI 自检失败：$($process.ExitCode)" }
  Write-Output "PORTABLE_VERIFY_PASS files=$($lines.Count) relocated=$package"
}
finally {
  $parent = [System.IO.Path]::GetFullPath($smokeRoot).TrimEnd('\') + '\'
  $target = [System.IO.Path]::GetFullPath($smokeDir)
  if (-not $target.StartsWith($parent, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "拒绝清理非测试目录：$target"
  }
  if (Test-Path -LiteralPath $target) {
    Remove-Item -LiteralPath $target -Recurse -Force
  }
}
