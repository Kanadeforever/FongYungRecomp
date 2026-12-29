@echo off
setlocal
"%SystemRoot%\System32\chcp.com" 65001 >nul
REM 启动只需已经部署的 Python，不触发工具链在线更新。  
REM 本机编译时复用构建生成的虚拟环境，保留便携 Python 的优先级。  
if not exist "%~dp0..\.build\toolchain\python\python.exe" if exist "%~dp0..\.build\local_venv\Scripts\python.exe" (
    "%~dp0..\.build\local_venv\Scripts\python.exe" -X utf8 "%~dp0build.py" run %*
    exit /b
)
call "%~dp0tools\portable_env.bat"
if errorlevel 1 (
    echo 便携 Python 不存在，请先完成本地构建或运行 setup_toolchain.bat。  
    exit /b 1
)
"%FY_TC%\python\python.exe" "%~dp0build.py" run %*
exit /b %errorlevel%
