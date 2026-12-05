Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Invoke-E1SafeFlash {
    param(
        [Parameter(Mandatory = $true)][string]$Plan,
        [Parameter(Mandatory = $true)][ValidateSet('Debian13', 'Stock')][string]$Mode,
        [string]$ImageDirectory,
        [string]$BackupDirectory,
        [string]$RootDirectory = '',
        [switch]$DryRun,
        [switch]$VerifyAll,
        [switch]$Reboot
    )
    if ($DryRun -and $Reboot) { throw '-DryRun cannot be combined with -Reboot.' }
    $root = if ($RootDirectory) { $RootDirectory } elseif ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
    $logs = Join-Path $root 'flash_logs'
    $null = New-Item -ItemType Directory -Force -Path $logs
    $stamp = Get-Date -Format 'yyyyMMdd_HHmmss_fff'
    $transcript = Join-Path $logs ($Mode + '_' + $stamp + '_launcher.log')
    $null = Start-Transcript -Path $transcript
    try {
        if (-not [Environment]::Is64BitOperatingSystem) { throw 'Windows x64 is required.' }
        $planPath = (Resolve-Path -LiteralPath $Plan).Path
        $source = Join-Path $root 'rk_safe_flasher.cs'
        $exe = Join-Path $root 'rk_safe_flasher.exe'
        $csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
        if (-not (Test-Path -LiteralPath $exe) -or (Get-Item -LiteralPath $source).LastWriteTimeUtc -gt (Get-Item -LiteralPath $exe).LastWriteTimeUtc) {
            if (-not (Test-Path -LiteralPath $csc)) { throw 'Missing .NET Framework 4.x x64 csc.exe.' }
            Write-Host 'Compiling native Windows x64 Rockusb client...'
            & $csc /nologo /platform:x64 /optimize+ /target:exe /reference:System.Web.Extensions.dll "/out:$exe" $source | Out-Host
            if ($LASTEXITCODE -ne 0) { throw "csc.exe failed: exit $LASTEXITCODE" }
        }

        # Resolve paths before writing a temporary plan in a different directory.
        $planObject = Get-Content -LiteralPath $planPath -Raw -Encoding UTF8 | ConvertFrom-Json
        $planDir = Split-Path -Parent $planPath
        foreach ($key in @('ddr', 'usbplug')) {
            $value = $planObject.$key
            if (-not [IO.Path]::IsPathRooted($value)) { $planObject.$key = [IO.Path]::GetFullPath((Join-Path $planDir $value)) }
        }
        foreach ($entry in $planObject.entries) {
            $image = [string]$entry.image
            if ($Mode -eq 'Debian13' -and $entry.kind -eq 'partition' -and $image -match '^\.\./images/') {
                $entry.image = [IO.Path]::GetFullPath((Join-Path $ImageDirectory ([IO.Path]::GetFileName($image))))
            } elseif ($entry.kind -eq 'partition' -and [IO.Path]::IsPathRooted($image) -and $BackupDirectory) {
                $entry.image = [IO.Path]::GetFullPath((Join-Path (Join-Path $BackupDirectory 'raw') ([IO.Path]::GetFileName($image))))
            } elseif (-not [IO.Path]::IsPathRooted($image)) {
                $entry.image = [IO.Path]::GetFullPath((Join-Path $planDir $image))
            }
        }
        $runtimePlan = Join-Path $logs ($Mode + '_' + $stamp + '_resolved_plan.json')
        $planObject | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $runtimePlan -Encoding UTF8
        $nativeLog = Join-Path $logs ($Mode + '_' + $stamp + '_preflight.log')
        Write-Host 'Safety preflight: validate ALL images, SHA256, GPT CRCs and write ranges without opening USB.'
        & $exe --plan $runtimePlan --dry-run --log $nativeLog | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "Preflight rejected the plan: exit $LASTEXITCODE. No USB was opened." }
        if ($DryRun) { Write-Host 'Dry-run complete; no USB access.'; return }

        Write-Host ''
        Write-Host '警告：即将写入搜狗 E1 的 eMMC，所选分区数据将被覆盖。' -ForegroundColor Yellow
        Write-Host '硬编码保护：LBA 34..0x1FFF 原厂 DDR V1.29 + Boot1 永不写入。'
        if ($Mode -eq 'Debian13') {
            Write-Host 'Debian 13 RAUC A/B 保留原厂 IDB 和 trust；使用 plans/debian13_ab.json 及 images/ 全部 raw 镜像。'
        } else {
            Write-Host '恢复原厂 GPT 及所有已备份分区（包括显式授权的原厂 trust）。'
        }
        foreach ($warning in $planObject.warnings) { Write-Host $warning -ForegroundColor Yellow }
        Write-Host '原厂 sdcard 未备份，刷入 Debian 后原 sdcard 文件可能丢失；回滚不会恢复它们。' -ForegroundColor Yellow
        $token = if ($Mode -eq 'Debian13') { 'FLASH_DEBIAN13' } else { 'RESTORE_STOCK' }
        if ((Read-Host "第一次确认：输入 $token") -cne $token) { throw 'Cancelled: first confirmation did not match.' }
        if ((Read-Host '第二次确认：确认仅连接一台搜狗 E1，已接受数据丢失，输入 E1') -cne 'E1') { throw 'Cancelled: second confirmation did not match.' }
        Write-Host '请关机，按住【音量+】插入 USB 数据线进入 Loader；须已安装 rockusb.sys。'
        Write-Host '开始后不要断电、不要拔线。原厂 Loader 将临时切入 Maskrom 并仅在 RAM 加载 DDR + nolimit usbplug。'
        $nativeArgs = @('--plan', $runtimePlan, '--flash', '--log', (Join-Path $logs ($Mode + '_' + $stamp + '_flash.log')))
        if ($VerifyAll) { $nativeArgs += '--verify-all' }
        if ($Reboot) { $nativeArgs += '--reboot' }
        & $exe @nativeArgs | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "Flashing/verification failed: exit $LASTEXITCODE. Do not boot partially written firmware. Inspect flash_logs and keep Loader/Maskrom recovery available." }
        if ($Reboot) {
            Write-Host '全部验证通过，已按显式 -Reboot 请求重启。' -ForegroundColor Green
        } else {
            Write-Host '全部计划写入及读回验证通过。未发送重启命令。现在可以拔掉 USB，再按电源键开机。' -ForegroundColor Green
        }
        Write-Host "日志：$logs"
    } finally {
        $null = Stop-Transcript
    }
}
