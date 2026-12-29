@echo off
setlocal
"%SystemRoot%\System32\chcp.com" 65001 >nul
REM 所有安装和下载都在项目内；脚本不修改系统环境。  
set "FY_PROJECT_ROOT=%~dp0.."
set "FY_SETUP_SCRIPT=%~dp0tools\setup_toolchain.ps1"
call "%~dp0tools\portable_env.bat" --prepare
if errorlevel 1 exit /b 1
REM 显式读取 UTF-8 无 BOM，兼容 Windows PowerShell 5.1 的默认编码行为。  
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -Command "[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false); try { & ([scriptblock]::Create([IO.File]::ReadAllText($env:FY_SETUP_SCRIPT,[Text.Encoding]::UTF8))); exit 0 } catch { Write-Error $_; exit 1 }"
if errorlevel 1 (
    echo 工具链准备失败，请检查 %FY_STATE%\logs\toolchain-setup.log 及终端输出。  
    exit /b 1
)
exit /b 0
