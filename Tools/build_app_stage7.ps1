# 阶段七APP目标构建：从全部源码构建Debug/Release，不依赖旧objects.list。
param(
    [string]$Toolchain = 'D:\software\STM32CubeCLT_1.21.0\GNU-tools-for-STM32\bin' # ARM 编译器目录。
)
$ErrorActionPreference = 'Stop' # 任何工具失败都终止矩阵构建。
$taskRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..')) # 独立 UDS 项目根目录。
$taskProject = Join-Path $taskRoot 'H743_UDS_AppDemo' # CubeMX/CubeIDE APP工程，与Boot链接地址不同。
$taskGcc = Join-Path $Toolchain 'arm-none-eabi-gcc.exe' # C 与汇编的编译入口。
$taskSize = Join-Path $Toolchain 'arm-none-eabi-size.exe' # ELF 内存占用统计工具。
$taskObjcopy = Join-Path $Toolchain 'arm-none-eabi-objcopy.exe' # 生成烧录用 BIN。
$taskResults = [Collections.Generic.List[object]]::new() # Debug与Release两种真实链接结果。
$taskSourceDirs = @('Core\Src','Drivers\STM32H7xx_HAL_Driver\Src') # 所有实际参与构建的源码层。
$taskSources = @($taskSourceDirs | ForEach-Object {
    Get-ChildItem -LiteralPath (Join-Path $taskProject $_) -Filter '*.c' -File
} | Sort-Object FullName) # 排序保证可重复，并自动纳入APP安全复位与共享请求文件。
$taskIncludeDirs = @('Core\Inc',
    'Drivers\STM32H7xx_HAL_Driver\Inc','Drivers\STM32H7xx_HAL_Driver\Inc\Legacy',
    'Drivers\CMSIS\Device\ST\STM32H7xx\Include','Drivers\CMSIS\Include') # 与 CubeIDE 工程一致的本地头文件。
$taskIncludes = @($taskIncludeDirs | ForEach-Object { '-I' + (Join-Path $taskProject $_) }) +
    @("-I$taskRoot\Shared\Inc") # 共享BootRequest内存/结构合同。
$taskCpu = @('-mcpu=cortex-m7','-mfpu=fpv5-d16','-mfloat-abi=hard','-mthumb') # H743 Cortex-M7 硬浮点 ABI。
$taskDefines = @('-DUSE_PWR_LDO_SUPPLY','-DUSE_HAL_DRIVER','-DSTM32H743xx') # APP目标HAL编译契约。

<#
@brief 执行目标工具并检查退出码，保存该构建的所有输出。
@Pro 目标编译包含多个文件，必须在第一个错误处停止，不能让链接旧对象掩盖错误。
1. 接收工具完整路径和参数数组，按原始参数边界启动工具，避免 PowerShell 拆开逗号链接参数。
2. 捕获标准输出和错误输出，加入当前构建日志集合。
3. 输出编译器诊断供人工复核；退出码非零时立即抛出异常。
@param Program 工具完整路径。
@param Arguments 工具参数数组。
@param Log 当前构建的日志集合。
@return 无返回值；工具失败时抛出异常。
#>
function Invoke-Stage7AppTool {
    param([string]$Program, [string[]]$Arguments, [Collections.Generic.List[string]]$Log)
    $taskOutput = & $Program @Arguments 2>&1 # 一个数组元素就是一个命令参数。
    $taskCode = $LASTEXITCODE # 保存原生工具退出码。
    foreach ($taskLine in $taskOutput) { # 既保留日志，又将警告/错误直接显示给开发者。
        $Log.Add([string]$taskLine)
        Write-Host $taskLine
    }
    if ($taskCode -ne 0) { throw "$Program failed: $taskCode" } # 禁止继续使用残留对象或 ELF。
}

$taskName = 'APP' # AppDemo只有Debug/Release，不复制Boot的通道选择或UDS协议层。
    foreach ($taskMode in @('Debug','Release')) { # 不把 Debug 链接结果冒充 Release。
        $taskBuild = Join-Path $taskProject "Build\Stage7\$taskMode" # 与 CubeIDE 自动生成目录隔离。
        New-Item -ItemType Directory -Force -Path $taskBuild | Out-Null # 不清除任何用户文件。
        $taskLog = [Collections.Generic.List[string]]::new() # 当前完整构建的编译和链接输出。
        $taskObjects = [Collections.Generic.List[string]]::new() # 只收集本轮成功编译的对象。
        $taskOptimization = if ($taskMode -eq 'Debug') { '-O0' } else { '-Os' } # 调试可读性与发布体积分别验证。
        $taskFlags = $taskCpu + @('-std=gnu11','-g3',$taskOptimization,
            '-ffunction-sections','-fdata-sections','-Wall','--specs=nano.specs') +
            $taskDefines + $taskIncludes # 每个文件采用一致的HAL与ABI配置。
        Write-Host "Building $taskName $taskMode from $($taskSources.Count) C sources ..."
        foreach ($taskSource in $taskSources) { # 不使用过期 makefile 或 objects.list。
            $taskRelative = $taskSource.FullName.Substring($taskProject.Length + 1) # 保持源码层级，防止同名文件覆盖。
            $taskObject = Join-Path $taskBuild ([IO.Path]::ChangeExtension($taskRelative,'.o')) # 当前源文件对应的对象。
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $taskObject) | Out-Null
            Invoke-Stage7AppTool $taskGcc ($taskFlags + @('-c',$taskSource.FullName,'-o',$taskObject)) $taskLog
            $taskObjects.Add($taskObject) # 仅成功编译后才加入链接列表。
        }
        $taskStartup = Join-Path $taskProject 'Core\Startup\startup_stm32h743iitx.s' # H743 中断向量与复位入口。
        $taskStartupObject = Join-Path $taskBuild 'startup.o' # 本轮新编译的启动对象。
        Invoke-Stage7AppTool $taskGcc ($taskCpu + @('-g3','-x','assembler-with-cpp','-c',$taskStartup,'-o',$taskStartupObject)) $taskLog
        $taskObjects.Add($taskStartupObject)
        $taskResponse = Join-Path $taskBuild 'objects.rsp' # 参数响应文件避免 Windows 命令行长度限制。
        $taskObjects | ForEach-Object { '"' + $_.Replace('\','/') + '"' } |
            Set-Content -LiteralPath $taskResponse -Encoding ASCII # 此处只写生成的构建参数，不改源码。
        $taskElf = Join-Path $taskBuild 'H743_UDS_AppDemo.elf' # 可调试的完整目标镜像。
        $taskMap = Join-Path $taskBuild 'H743_UDS_AppDemo.map' # 内存布局和各模块链接证据。
        $taskBin = Join-Path $taskBuild 'H743_UDS_AppDemo.bin' # 可用于烧录的连续 Flash 镜像。
        $taskLink = $taskCpu + @('-o',$taskElf,"@$taskResponse",
            "-T$taskProject\STM32H743IITX_FLASH.ld",'--specs=nosys.specs','--specs=nano.specs',
            "-Wl,-Map=$taskMap",'-Wl,--gc-sections','-static','-Wl,--start-group','-lc','-lm','-Wl,--end-group')
        Invoke-Stage7AppTool $taskGcc $taskLink $taskLog # 链接脚本限制 APP Flash 为 1792 KiB。
        Invoke-Stage7AppTool $taskObjcopy @('-O','binary',$taskElf,$taskBin) $taskLog
        Invoke-Stage7AppTool $taskSize @($taskElf) $taskLog
        $taskBytes = (Get-Item -LiteralPath $taskBin).Length # BIN 包含加载地址跨度，比只看 text 更直接。
        if ($taskBytes -gt 1835008) { throw "$taskName $taskMode exceeds APP 1792 KiB: $taskBytes" }
        $taskWarnings = @($taskLog | Where-Object { $_ -match 'warning:' }).Count # 将警告量明示，不默认为零。
        $taskLog | Set-Content -LiteralPath "$taskBuild\build.log" -Encoding UTF8 # 保存真实构建输出。
        $taskResults.Add([pscustomobject]@{Channel=$taskName;Mode=$taskMode;Status='PASS';
            CSourceCount=$taskSources.Count;BinBytes=$taskBytes;Warnings=$taskWarnings;Elf=$taskElf;Map=$taskMap})
    }
$taskResults | ConvertTo-Json -Depth 3 |
    Set-Content -LiteralPath "$taskProject\Build\Stage7\results.json" -Encoding UTF8 # 汇总两个APP构建，非说明文档。
$taskResults | Format-Table Channel,Mode,Status,CSourceCount,BinBytes,Warnings
Write-Host 'Stage7App ARM build matrix: ALL PASS'
