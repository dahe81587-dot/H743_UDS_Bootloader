param(
  [string]$Compiler = 'C:\ClionToolchains\mingw64\bin\gcc.exe',
  [switch]$Sanitize
)

$ErrorActionPreference = 'Stop'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Root = Resolve-Path (Join-Path $Here '..\..')
$Build = Join-Path $Here 'build'
New-Item -ItemType Directory -Force -Path $Build | Out-Null

$Common = @('-std=c11','-Wall','-Wextra','-Werror','-Wno-format','-g','-DUDS_SYS=0','-DUDS_CUSTOM_MILLIS=1','-DUDS_TP_MTU=256')
if ($Sanitize) { $Common += '-fsanitize=address,undefined' }

& $Compiler @Common "-I$Root\ThirdParty\iso14229" "-I$Root\H743_UDS_Boot\App\Inc" "-I$Root\H743_UDS_Boot\Middleware\Port\Inc" "$Here\test_isotp_transport.c" "$Root\H743_UDS_Boot\Middleware\Port\Src\iso14229_stm32_fdcan.c" -o "$Build\test_isotp_transport.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$Build\test_isotp_transport.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$VendorCommon = $Common | Where-Object { $_ -ne '-Werror' }
& $Compiler @VendorCommon "-I$Root\ThirdParty\iso14229" "$Here\test_iso14229_security.c" -o "$Build\test_iso14229_security.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$Build\test_iso14229_security.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& $Compiler @Common "-I$Root\Shared\Inc" "-I$Root\H743_UDS_Boot\App\Inc" "-I$Root\H743_UDS_Boot\Core\Inc" "$Here\test_update_manager.c" "$Root\H743_UDS_Boot\App\Src\update_manager.c" "$Root\H743_UDS_Boot\App\Src\crc32.c" -o "$Build\test_update_manager.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$Build\test_update_manager.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $Compiler @Common "-I$Here\stage4_stubs" "-I$Root\H743_UDS_AppDemo\Core\Inc" "$Here\test_app_boot.c" "$Root\H743_UDS_AppDemo\Core\Src\app_boot_control.c" -o "$Build\test_app_boot.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$Build\test_app_boot.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $Compiler @Common "-I$Root\Tests\app_diag_host\stubs" "-I$Root\H743_UDS_AppDemo\Core\Inc" "-I$Root\Shared\Inc" "$Root\Tests\app_diag_host\test_app_diag_entry.c" "$Root\H743_UDS_AppDemo\Core\Src\app_diag_entry.c" -o "$Build\test_app_diag_entry.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$Build\test_app_diag_entry.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $Compiler @Common '-ffunction-sections' '-fdata-sections' '-Wl,--gc-sections' "-I$Here\stage4_stubs" "-I$Root\ThirdParty\iso14229" "-I$Root\Shared\Inc" "-I$Root\H743_UDS_Boot\App\Inc" "-I$Root\H743_UDS_Boot\Core\Inc" "$Here\test_uds_reset.c" -o "$Build\test_uds_reset.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$Build\test_uds_reset.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& $Compiler @Common "-I$Here\watchdog_stubs" "-I$Root\H743_UDS_Boot\Core\Inc" "$Here\test_watchdog.c" "$Root\H743_UDS_Boot\Core\Src\watchdog_if.c" -o "$Build\test_watchdog.exe"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& "$Build\test_watchdog.exe"
exit $LASTEXITCODE
