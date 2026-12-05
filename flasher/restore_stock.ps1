[CmdletBinding()]
param(
    [string]$Plan = '',
    [string]$BackupDirectory = '',
    [switch]$DryRun,
    [switch]$VerifyAll,
    [switch]$Reboot
)
$ErrorActionPreference = 'Stop'
try {
    $ScriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
    if (-not $BackupDirectory) { $BackupDirectory = Join-Path $ScriptDir 'stock_backup' }
    if (-not $Plan) { $Plan = Join-Path $ScriptDir 'plans\restore_stock.json' }
    . (Join-Path $ScriptDir 'flash_common.ps1')
    Invoke-E1SafeFlash -Plan $Plan -Mode Stock -BackupDirectory $BackupDirectory -RootDirectory $ScriptDir -DryRun:$DryRun -VerifyAll:$VerifyAll -Reboot:$Reboot
    exit 0
} catch {
    Write-Host ("失败/已取消：" + $_.Exception.Message) -ForegroundColor Red
    exit 2
}
