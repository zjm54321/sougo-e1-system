param(
    [string]$OutputDirectory = (Join-Path $env:LOCALAPPDATA 'E1Flasher\build')
)
$ErrorActionPreference = 'Stop'
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $compiler)) {
    $compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe'
}
if (-not (Test-Path -LiteralPath $compiler)) { throw '未找到 Windows .NET Framework 4.x csc.exe。请安装 .NET Framework 4.8。' }
$output = [IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Force -Path $output | Out-Null
$sources = @('RockUsb.cs', 'FlasherEngine.cs', 'MainForm.cs', 'Program.cs') |
    ForEach-Object { Join-Path $PSScriptRoot $_ }
$exe = Join-Path $output 'E1Flasher.exe'
& $compiler /nologo /langversion:5 /target:winexe /platform:x64 /optimize+ /warn:4 /warnaserror+ `
    /reference:System.dll /reference:System.Core.dll /reference:System.Drawing.dll `
    /reference:System.Windows.Forms.dll /reference:System.Web.Extensions.dll `
    "/win32manifest:$(Join-Path $PSScriptRoot 'app.manifest')" "/out:$exe" $sources
if ($LASTEXITCODE -ne 0) { throw "编译失败，csc.exe 退出码 $LASTEXITCODE" }
Write-Host "编译完成（纯源码目录不产生二进制）：$exe"
Write-Host "启动：& '$exe'"
Write-Host "离线自检：& '$exe' --self-test"
