param(
    [string]$Python = 'python',
    [string]$Compiler = 'C:\ClionToolchains\mingw64\bin\gcc.exe',
    [int]$ModelCycles = 2,
    [switch]$SkipCModel,
    [switch]$RunBootRegression
)
$ErrorActionPreference = 'Stop'
# 所有新增PC测试/模型入口放在当前文件夹；既有Boot构建脚本保留路径兼容。
& $Python -X utf8 -B (Join-Path $PSScriptRoot 'run_tests.py')
if ($LASTEXITCODE -ne 0) { throw 'PC软件测试失败；查看本轮records。' }
if (-not $SkipCModel) {
    & $Python -X utf8 -B (Join-Path $PSScriptRoot 'verify_c_boot.py') --compiler $Compiler --cycles $ModelCycles
    if ($LASTEXITCODE -ne 0) { throw 'PC与实际C Boot模型互操作失败；不声明硬件通过。' }
}
if ($RunBootRegression) {
    $taskProjectRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
    $taskShell = (Get-Process -Id $PID).Path
    & $taskShell -NoProfile -File (Join-Path $taskProjectRoot 'Tests\host\run_stage7.ps1') -Compiler $Compiler
    if ($LASTEXITCODE -ne 0) { throw '既有Boot主机回归失败。' }
}
Write-Host '软件检查完成；未打开USBCAN2，未刷写实际ECU，实板验收仍需单独执行。'
