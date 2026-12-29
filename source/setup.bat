@echo off  
setlocal
"%SystemRoot%\System32\chcp.com" 65001 >nul
REM 安装固定的分析工具依赖；使用当前 Python 环境，允许传入 pip 的离线目录参数。  
python -m pip install -r "%~dp0config\requirements.txt" %*
exit /b %errorlevel%
