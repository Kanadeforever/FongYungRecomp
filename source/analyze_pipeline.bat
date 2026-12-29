@echo off  
setlocal
"%SystemRoot%\System32\chcp.com" 65001 >nul
REM 从 PATH 选择 Python；本入口只进行静态研究，不生成可运行游戏。  
if "%~1"=="" (
    echo 用法：analyze_pipeline.bat 原版EXE路径 [--metadata-only] [--engine checked/current/both]  
    exit /b 2
)
where python >nul 2>nul
if errorlevel 1 (
    echo 找不到 Python，请将 Python 加入 PATH。  
    exit /b 3
)
REM Python 依赖可以先运行 setup.bat 安装；静态分析不修改原版。  
python "%~dp0tools\pipeline.py" %*
exit /b %errorlevel%
