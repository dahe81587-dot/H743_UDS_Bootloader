# 阶段七软件验收入口：保存独立运行证据，不自动发布、不执行Git、不生成函数说明文档。
param(
    [string]$Compiler = 'C:\ClionToolchains\mingw64\bin\gcc.exe', # 主机测试编译器。
    [switch]$BuildTargets, # 显式要求本轮重建Boot四配置及AppDemo两配置，绝不把旧产物计作新构建。
    [string]$Toolchain = 'D:\software\STM32CubeCLT_1.21.0\GNU-tools-for-STM32\bin' # ARM工具链目录。
)
$ErrorActionPreference = 'Stop' # 编译、断言或证据写入失败都中止本轮。
$taskRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..')) # 独立UDS工程根目录。
$taskRunId = (Get-Date).ToString('yyyyMMdd_HHmmss_fff') # 每次验收独立目录，保留先前证据。
$taskRecord = Join-Path $taskRoot "Tests\records\stage7\$taskRunId" # 当前验收日志/JSON/镜像快照目录。
$taskPort = Join-Path $taskRoot 'H743_UDS_Boot\Middleware\Port' # 真实协议适配层。
$taskApp = Join-Path $taskRoot 'H743_UDS_Boot\App' # 真实更新状态机和CRC。
$taskChecks = [Collections.Generic.List[object]]::new() # 本轮确实执行的检查，不能继承上轮PASS。
$taskShell = (Get-Process -Id $PID).Path # 当前PowerShell路径，不依赖系统PATH。
$env:Path = (Split-Path -Parent $Compiler) + ';' + $env:Path # 主机测试动态运行库可见。
New-Item -ItemType Directory -Force -Path $taskRecord | Out-Null # 仅新增运行目录，不删除或覆盖原证据。

<#
@brief 执行本轮测试或构建工具，记录日志并检查退出码。
@Pro 验收必须同时有执行证据和成功退出码，不能用旧EXE或只看PASS文本替代。
1. 按参数数组启动工具，保留路径、逗号和宏参数的边界。
2. 将本轮输出写入独立日志，同时打印到执行窗口。
3. 检查原生退出码；失败立即抛出错误，终止后续发布候选整理。
@param Program 工具完整路径。
@param Arguments 工具参数数组。
@param Name 日志文件名，不含路径。
@return 无返回值；执行失败抛出异常。
#>
function Invoke-Stage7Checked {
    param([string]$Program, [string[]]$Arguments, [string]$Name)
    $taskOutput = & $Program @Arguments 2>&1 # 统一捕获编译器诊断及测试断言输出。
    $taskCode = $LASTEXITCODE # 输出处理前保存工具原始退出码。
    $taskOutput | Set-Content -LiteralPath (Join-Path $taskRecord ($Name + '.log')) -Encoding UTF8 # 本轮证据。
    $taskOutput | ForEach-Object { Write-Host $_ } # 便于及时查看真实结果。
    if ($taskCode -ne 0) { throw "$Name failed: $taskCode" } # 禁止失败后继续执行旧产物。
}

<#
@brief 生成一个文件的项目相对路径、大小和SHA-256记录。
@Pro 发布候选必须能对应源码与镜像；哈希用于识别内容，不证明硬件功能或许可证合规。
1. 解析文件的绝对路径并读取实际文件信息。
2. 转为项目相对路径，计算当前字节内容的SHA-256。
3. 返回记录，供调用者写入机器可读验收清单。
@param Path 项目内现存文件路径。
@return 路径、字节数和SHA-256对象。
#>
function Get-Stage7FileRecord {
    param([string]$Path)
    $taskFile = Get-Item -LiteralPath $Path # 仅只读取得现有文件。
    return [pscustomobject]@{Path=$taskFile.FullName.Substring($taskRoot.Length + 1).Replace('\','/');
        Bytes=$taskFile.Length;Sha256=(Get-FileHash -LiteralPath $taskFile.FullName -Algorithm SHA256).Hash} # 内容快照指纹。
}

try { # 全流程失败同样要留下明确FAIL记录，不生成正式版本标签。
    Invoke-Stage7Checked $taskShell @('-NoProfile','-File',"$PSScriptRoot\run_stage6.ps1",'-Compiler',$Compiler) 'regression_stage1_to6'
    $taskChecks.Add([pscustomobject]@{Id='regression_stage1_to6';Status='通过';Kind='host-model'}) # 实際执行才记通过。
    $taskExe = Join-Path $taskRecord 'test_stage7_cycle.exe' # 本轮新测试程序，不复用旧EXE。
    $taskFlags = @('-std=c11','-Wall','-Wextra','-Werror','-Wno-format','-g',
        '-DUDS_SYS=0','-DUDS_CUSTOM_MILLIS=1','-DUDS_TP_MTU=256') # 与目标诊断容量契约一致。
    $taskIncludes = @("-I$PSScriptRoot\stage4_stubs","-I$taskRoot\ThirdParty\iso14229",
        "-I$taskRoot\Shared\Inc","-I$taskRoot\H743_UDS_Boot\Core\Inc","-I$taskApp\Inc","-I$taskPort\Inc") # HAL模型优先。
    $taskSources = @("$PSScriptRoot\test_stage7_cycle.c","$taskApp\Src\update_manager.c",
        "$taskApp\Src\crc32.c","$taskPort\Src\iso14229_stm32_fdcan.c","$taskPort\Src\uds_request_guard.c") # 真实生产算法。
    Invoke-Stage7Checked $Compiler ($taskFlags + $taskIncludes + $taskSources + @('-o',$taskExe)) 'compile_stage7_cycle'
    Invoke-Stage7Checked $taskExe @() 'test_stage7_cycle' # 20轮真实软件链、模型复位与启动准入。
    $taskChecks.Add([pscustomobject]@{Id='integrated_20_cycles';Status='通过';Kind='host-model';
        Limitation='未执行真实APP入口，未验证CAN电气、Cache/ECC或物理复位。'}) # 明确模型验证边界。
    if ($BuildTargets) { # 只有显式本轮构建才复制目标产物，旧Build目录不能替代当前证据。
        Invoke-Stage7Checked $taskShell @('-NoProfile','-File',"$taskRoot\Tools\build_stage6.ps1",'-Toolchain',$Toolchain) 'boot_four_builds'
        Invoke-Stage7Checked $taskShell @('-NoProfile','-File',"$taskRoot\Tools\build_app_stage7.ps1",'-Toolchain',$Toolchain) 'app_two_builds'
        $taskChecks.Add([pscustomobject]@{Id='arm_six_builds';Status='通过';Kind='compiler-linker'}) # 不是CubeIDE GUI验收。
        foreach ($taskProject in @('H743_UDS_Boot','H743_UDS_AppDemo')) { # Boot与APP各自保存真实镜像。
            $taskStage = if ($taskProject -eq 'H743_UDS_Boot') { 'Stage6' } else { 'Stage7' } # 使用各自构建入口输出。
            $taskOutputRoot = Join-Path $taskRoot "$taskProject\Build\$taskStage" # 只读取本轮构建完成的目录。
            foreach ($taskArtifact in Get-ChildItem -LiteralPath $taskOutputRoot -Recurse -File |
                Where-Object { $_.Extension -in @('.elf','.map','.bin','.log','.json') }) { # 不复制大量中间对象。
                $taskDestination = Join-Path $taskRecord ("artifacts\$taskProject\" +
                    $taskArtifact.FullName.Substring($taskOutputRoot.Length + 1)) # 保留配置层级。
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $taskDestination) | Out-Null
                Copy-Item -LiteralPath $taskArtifact.FullName -Destination $taskDestination # 原产物不移动、不删除。
            }
        }
    } else {
        $taskChecks.Add([pscustomobject]@{Id='arm_six_builds';Status='未执行';Kind='compiler-linker'}) # 明确未做本轮构建。
    }
    $taskLicensePaths = @('ThirdParty\iso14229\LICENSE','ThirdParty\iso14229\VERSION.md',
        'ThirdParty\iso14229\PATCHES.md','ThirdParty\iso14229\LOCAL_PATCHES.json') # 固定来源及全部本地补丁记录。
    foreach ($taskProject in @('H743_UDS_Boot','H743_UDS_AppDemo')) { # 两工程分别保留导入组件的原始许可文本。
        $taskLicensePaths += "$taskProject\Drivers\CMSIS\LICENSE.txt",
            "$taskProject\Drivers\CMSIS\Device\ST\STM32H7xx\LICENSE.txt",
            "$taskProject\Drivers\STM32H7xx_HAL_Driver\LICENSE.txt"
    }
    $taskLicenses = @($taskLicensePaths | ForEach-Object { # 清单仅记录原文与哈希，不作法律合规结论。
        $taskFullPath = Join-Path $taskRoot $_ # 固定项目内目标，不读系统无关文件。
        $taskLicenseRecord = Get-Stage7FileRecord $taskFullPath # 文件缺失直接失败，不能补造许可。
        $taskLicenseCopy = Join-Path $taskRecord ("licenses\" + $_) # 候选运行中保留许可证原文副本。
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $taskLicenseCopy) | Out-Null
        Copy-Item -LiteralPath $taskFullPath -Destination $taskLicenseCopy # 不修改原许可文字。
        $taskLicenseRecord # 返回本项清单对象。
    })
    $taskSourceRoots = @('H743_UDS_Boot\App','H743_UDS_Boot\Core','H743_UDS_Boot\Middleware',
        'H743_UDS_Boot\Drivers','H743_UDS_AppDemo\Core','H743_UDS_AppDemo\Drivers','Shared','ThirdParty\iso14229','Tools','Tests\host') # 构建及所有测试夹具输入层。
    $taskFiles = @($taskSourceRoots | ForEach-Object {
        Get-ChildItem -LiteralPath (Join-Path $taskRoot $_) -Recurse -File |
            Where-Object { $_.Extension -in @('.c','.h','.s','.py','.ps1','.json') -and
                $_.FullName -notmatch '\\(build|records)\\' } # 不混入旧结果、ELF或缓存，包含被复用的阶段六夹具。
    }) # 记录算法、配置工具与补丁清单实际内容。
    $taskFiles += Get-Item -LiteralPath "$taskRoot\README.md","$PSScriptRoot\test_stage7_cycle.c",
        "$PSScriptRoot\run_stage7.ps1" # 顶层验收合同及本阶段入口一并可追溯。
    foreach ($taskProject in @('H743_UDS_Boot','H743_UDS_AppDemo')) {
        $taskFiles += Get-ChildItem -LiteralPath (Join-Path $taskRoot $taskProject) -File |
            Where-Object { $_.Extension -in @('.ioc','.ld','.cproject','.project') -or $_.Name -in @('.cproject','.project') } # 生成/构建/部署合同。
    }
    $taskHashes = @($taskFiles | Sort-Object FullName -Unique |
        ForEach-Object { Get-Stage7FileRecord $_.FullName }) # 相同文件只记录一次。
    $taskArtifactHashes = if ($BuildTargets) { # 对本轮复制后的镜像快照计算指纹，不只记录工作目录文件名。
        @(Get-ChildItem -LiteralPath (Join-Path $taskRecord 'artifacts') -Recurse -File |
            ForEach-Object { Get-Stage7FileRecord $_.FullName }) # ELF/MAP/BIN/日志均可核对实际内容。
    } else { @() } # 未构建时不生成旧产物的本轮哈希证明。
    $taskPending = @('真实CAN A/B基础及负向总线验收','20次实板刷写/复位/APP执行',
        '多断点物理掉电恢复','STM706/WDI/NRST与长Flash操作波形',
        'CubeMX兼容版本重新生成与CubeIDE Clean Build','ASAN/UBSAN运行库与实际内存检查',
        '现有说明文档同步及整体源码来源/许可证发布审查') # 不因主机模型通过而消除这些正式发布条件。
    [pscustomobject]@{Stage=7;RunId=$taskRunId;SoftwareChecks=$taskChecks.ToArray();
        ReleaseStatus='阻塞';FormalReleaseAllowed=$false;Pending=$taskPending;
        RuntimeVersionNote='保留当前F180标识，不改版本号或建立Git标签。';
        Licenses=$taskLicenses;SourceHashes=$taskHashes;ArtifactHashes=$taskArtifactHashes} |
        ConvertTo-Json -Depth 8 | Set-Content -LiteralPath "$taskRecord\acceptance.json" -Encoding UTF8 # 机器验收记录，不是函数说明文档。
    Write-Host "Stage7 software checks passed; formal release BLOCKED. Evidence: $taskRecord" # 不能显示扩展版正式发布完成。
} catch {
    [pscustomobject]@{Stage=7;RunId=$taskRunId;Status='失败';FormalReleaseAllowed=$false;
        Error=$_.Exception.Message;CompletedChecks=$taskChecks.ToArray()} |
        ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$taskRecord\acceptance.json" -Encoding UTF8 # 失败也保留可复核证据。
    throw # 继续向调用者返回失败，不用日志写入成功覆盖测试失败。
}
