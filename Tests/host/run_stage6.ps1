# 阶段六软件回归入口；只生成 build 中的测试程序和结果，不修改既有代码或文档。
param(
    [string]$Compiler = 'C:\ClionToolchains\mingw64\bin\gcc.exe', # 主机 C 编译器的完整路径。
    [switch]$Sanitize # 显式启用 ASAN/UBSAN；缺少运行库时必须失败，不能当作已验证。
)
$ErrorActionPreference = 'Stop' # 任一脚本错误终止整个验收，避免输出伪成功。
$taskHere = $PSScriptRoot # 测试源码所在目录。
$taskRoot = [IO.Path]::GetFullPath((Join-Path $taskHere '..\..')) # 独立 Bootloader 项目根目录。
$taskBuild = Join-Path $taskHere 'build\stage6' # 本阶段独立输出目录，保留原有构建文件。
$taskResults = [Collections.Generic.List[object]]::new() # 各测试的可机器读取验收结果。
$taskResultPath = Join-Path $taskBuild $(if ($Sanitize) { 'results_sanitized.json' } else { 'results.json' }) # 普通回归与内存检查结果分开，失败不能继承上次PASS。
$taskPort = Join-Path $taskRoot 'H743_UDS_Boot\Middleware\Port' # ISO-TP、UDS 边界和通道适配层。
$taskApp = Join-Path $taskRoot 'H743_UDS_Boot\App' # 刷写流程与诊断服务。
$taskCommon = @('-std=c11','-Wall','-Wextra','-Werror','-Wno-format','-g',
    '-DUDS_SYS=0','-DUDS_CUSTOM_MILLIS=1','-DUDS_TP_MTU=256') # 与目标项目一致的诊断长度约束。
$taskIncludes = @("-I$taskRoot\ThirdParty\iso14229","-I$taskRoot\Shared\Inc",
    "-I$taskRoot\H743_UDS_Boot\Core\Inc","-I$taskApp\Inc","-I$taskPort\Inc") # 公共头文件搜索顺序。
New-Item -ItemType Directory -Force -Path $taskBuild | Out-Null # 仅创建输出目录，不删除已有内容。
$env:Path = (Split-Path -Parent $Compiler) + ';' + $env:Path # 使 MinGW 的运行时 DLL 对测试进程可见。
if ($Sanitize) { $taskCommon += '-fsanitize=address,undefined' } # 显式参数才开启额外内存检查。

<#
@brief 编译并运行一个阶段六测试，失败立即中止。
@Pro 为避免“编译失败但执行了旧程序”产生错误验收，本函数将编译和执行的退出码分开检查。
1. 根据测试名生成独立程序路径，将额外头文件放在公共头文件之前，使 HAL 模型优先匹配。
2. 编译指定的真实生产源码和测试夹具；失败时抛出错误，绝不执行旧程序。
3. 运行刚生成的程序，打印断言结果并检查进程退出码。
4. 将成功测试名、编译器和是否启用 Sanitizer 写入结果集合，供全部通过后统一保存。
@param Name 测试名称。
@param Sources 参与测试的源码路径数组。
@param Extra 特定测试的宏或模型头文件参数。
@return 无返回值；编译或断言失败时抛出异常。
#>
function Invoke-Stage6Case {
    param([string]$Name, [string[]]$Sources, [string[]]$Extra = @())
    $taskExe = Join-Path $taskBuild ($Name + '.exe') # 当前测试独立可执行文件。
    & $Compiler @taskCommon @Extra @taskIncludes @Sources '-o' $taskExe # 数组展开保留每个参数边界。
    if ($LASTEXITCODE -ne 0) { throw "$Name compile failed: $LASTEXITCODE" } # 禁止使用上次残留程序。
    $taskOutput = & $taskExe 2>&1 # 获取测试输出；断言失败会同时返回非零退出码。
    $taskCode = $LASTEXITCODE # 立即保存退出码，避免后续输出命令改变它。
    $taskOutput | ForEach-Object { Write-Host $_ } # 将具体通过项展示给执行者。
    if ($taskCode -ne 0) { throw "$Name assertions failed: $taskCode" }
    $taskResults.Add([pscustomobject]@{Name=$Name;Status='PASS';Compiler=$Compiler;
        Sanitize=[bool]$Sanitize;Output=($taskOutput -join [Environment]::NewLine)}) # 保存实际执行证据。
}

# 原有阶段一至五测试保持原样，通过子进程运行，防止其 exit 提前结束当前脚本。
[pscustomobject]@{Status='RUNNING';Sanitize=[bool]$Sanitize;StartedAt=(Get-Date).ToString('o')} |
    ConvertTo-Json | Set-Content -LiteralPath $taskResultPath -Encoding UTF8 # 新执行开始时清除该模式的旧通过标记。
try { # 把实际编译或断言失败保存为FAIL，不留下看似已通过的旧结果。
$taskPowerShell = (Get-Process -Id $PID).Path # 使用当前 PowerShell 的完整路径，避免 PATH 缺项。
$taskLegacyArgs = @('-NoProfile','-File',"$taskHere\run_tests.ps1",'-Compiler',$Compiler) # 原有回归入口。
if ($Sanitize) { $taskLegacyArgs += '-Sanitize' } # 原有测试也必须接受同样的内存检查。
& $taskPowerShell @taskLegacyArgs
if ($LASTEXITCODE -ne 0) { throw "Legacy regression failed: $LASTEXITCODE" } # 历史功能不允许退化。
$taskResults.Add([pscustomobject]@{Name='legacy_stage1_to5';Status='PASS';Sanitize=[bool]$Sanitize})

Invoke-Stage6Case 'isotp' @("$taskHere\test_stage6_isotp.c","$taskPort\Src\iso14229_stm32_fdcan.c")
Invoke-Stage6Case 'update' @("$taskHere\test_stage6_update.c","$taskApp\Src\update_manager.c","$taskApp\Src\crc32.c")
Invoke-Stage6Case 'image' @("$taskHere\test_stage6_image.c","$taskApp\Src\crc32.c")
Invoke-Stage6Case 'uds' @("$taskHere\test_stage6_uds.c","$taskApp\Src\update_manager.c",
    "$taskApp\Src\crc32.c","$taskPort\Src\iso14229_stm32_fdcan.c","$taskPort\Src\uds_request_guard.c") @("-I$taskHere\stage4_stubs")
foreach ($taskChannel in @(1,2)) { # 分别使用 CAN A 与 CAN B 编译同一份适配层，不复制诊断业务。
    Invoke-Stage6Case "can_$taskChannel" @("$taskHere\test_stage6_can.c","$taskApp\Src\can_if.c",
        "$taskPort\Src\fdcan_channel.c") @("-I$taskHere\fdcan_stubs","-DUDS_FDCAN_CHANNEL=$taskChannel")
}
# 错误通道必须在编译期被明确拒绝，而不能静默选择 CAN A。
$taskBadArgs = $taskCommon + @("-I$taskHere\fdcan_stubs") + $taskIncludes +
    @('-DUDS_FDCAN_CHANNEL=3','-c',"$taskPort\Src\fdcan_channel.c",'-o',"$taskBuild\invalid_channel.o")
$taskBadOutput = & $Compiler @taskBadArgs 2>&1 # 预期编译错误的完整输出。
$taskBadCode = $LASTEXITCODE # 判断 #error 是否真正生效。
if (($taskBadCode -eq 0) -or (($taskBadOutput -join ' ') -notmatch 'UDS_FDCAN_CHANNEL')) {
    throw 'Invalid channel was not rejected by the channel contract.'
}
$taskResults.Add([pscustomobject]@{Name='invalid_channel_rejected';Status='PASS'}) # 仅明确拒绝才记成功。
$taskResults | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $taskResultPath -Encoding UTF8 # 构建证据，不是说明文档。
Write-Host 'Stage6 host regression: ALL PASS'
} catch {
    [pscustomobject]@{Status='FAIL';Sanitize=[bool]$Sanitize;FailedAt=(Get-Date).ToString('o');
        Error=$_.Exception.Message;PassedCases=$taskResults.ToArray()} |
        ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $taskResultPath -Encoding UTF8 # 只保存本次执行证据，不伪造后续通过项。
    throw # 将原错误重新抛出，让调用进程同样收到失败退出码。
}
