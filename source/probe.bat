@echo off  
setlocal
"%SystemRoot%\System32\chcp.com" 65001 >nul
REM 使用 PATH 中的 Python 和 GNU 工具，不写死本机安装位置。  
if "%~1"=="" (
    echo 用法：probe.bat 原版EXE路径 [--cc gcc] [--catalog-only]  
    exit /b 2
)
where python >nul 2>nul
if errorlevel 1 (
    echo 找不到 Python，请将 Python 加入 PATH。  
    exit /b 3
)
REM 工具将所有临时生成的源码、原始算术字节和测试程序写入统一 .build 目录。  
python "%~dp0tools\analyze.py" %*
exit /b %errorlevel%
