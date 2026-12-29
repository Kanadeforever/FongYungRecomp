@echo off
setlocal
"%SystemRoot%\System32\chcp.com" 65001 >nul
set "FY_PLAYER_BUILD="
if "%~1"=="" for %%I in ("%~dp0..") do if /i "%%~nxI"==".build" set "FY_PLAYER_BUILD=1"
if defined FY_PLAYER_BUILD for %%I in ("%~dp0..\..\assets") do set "FY_PLAYER_ASSETS=%%~fI"
if defined FY_PLAYER_BUILD if not defined FY_SELECTED_GAME_EXE if not exist "%FY_PLAYER_ASSETS%\FongYung.exe" (
    echo 请将原版游戏文件放入与 .build 同级的 assets，再运行本批处理。  
    exit /b 2
)
set "FY_SOURCE_ASSETS="
if "%~1"=="" if not defined FY_PLAYER_BUILD (
    if not exist "%~dp0..\.archive\FongYung\FongYung.exe" (
        echo 请将游戏文件放入 .archive\FongYung，或运行 build_all.bat 并指定游戏目录。  
        exit /b 2
    )
    set "FY_SOURCE_ASSETS=%~dp0..\.archive\FongYung"
)
if defined FY_PLAYER_BUILD if defined FY_SELECTED_GAME_EXE (
    call "%~dp0tools\portable_env.bat" --prepare
    if errorlevel 1 exit /b 1
    set "FY_STAGE_SCRIPT=%~dp0tools\stage_player_input.ps1"
    "%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -Command "[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false); try { & ([scriptblock]::Create([IO.File]::ReadAllText($env:FY_STAGE_SCRIPT,[Text.Encoding]::UTF8))); exit 0 } catch { Write-Error $_; exit 1 }"
    if errorlevel 1 exit /b 1
)
REM 首次构建自动部署项目专用便携工具链，无需事先安装任何开发软件。  
call "%~dp0setup_toolchain.bat"
if errorlevel 1 exit /b 1
call "%~dp0tools\portable_env.bat"
if errorlevel 1 exit /b 1
if defined FY_PLAYER_BUILD (
    "%FY_TC%\python\python.exe" "%~dp0build.py" build "%FY_PLAYER_ASSETS%"
) else if defined FY_SOURCE_ASSETS (
    "%FY_TC%\python\python.exe" "%~dp0build.py" build "%FY_SOURCE_ASSETS%"
) else (
    "%FY_TC%\python\python.exe" "%~dp0build.py" build %*
)
exit /b %errorlevel%
