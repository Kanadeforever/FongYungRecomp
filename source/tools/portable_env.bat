@echo off
REM 由具有 setlocal 的调用方使用，只影响本次 CMD 及其子进程。  
for %%I in ("%~dp0..\..") do set "FY_ROOT=%%~fI"
set "FY_STATE=%FY_ROOT%\.build"
if "%FY_PLAYER_BUILD%"=="1" set "FY_STATE=%FY_ROOT%\work"
set "FY_TC=%FY_STATE%\toolchain"
if "%FY_PLAYER_BUILD%"=="1" set "FY_TC=%FY_STATE%\toolchain\prebuilt"
set "PYTHONUTF8=1"
set "PYTHONNOUSERSITE=1"
REM 不继承可能指向其他 Python、C/C++ 或 CMake 安装的配置。  
for %%V in (PYTHONHOME PYTHONPATH VIRTUAL_ENV CC CXX CFLAGS CXXFLAGS LDFLAGS CMAKE_PREFIX_PATH MSYSTEM MSYS2_PATH_TYPE HOME CHERE_INVOKING MSYS MSYS2_ARG_CONV_EXCL PKG_CONFIG_PATH PKG_CONFIG_LIBDIR CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH INCLUDE LIB) do set "%%V="
set "PATH=%FY_TC%\python;%FY_TC%\msys64\clang64\bin;%SystemRoot%\System32;%SystemRoot%"
if "%FY_PLAYER_BUILD%"=="1" set "PATH=%FY_TC%\python;%FY_TC%\llvm\bin;%FY_TC%\cmake\bin;%FY_TC%\ninja;%SystemRoot%\System32;%SystemRoot%"
REM 项目专用缓存、临时目录与用户目录，禁止依赖用户级 Python 配置。  
set "TEMP=%FY_STATE%\tmp"
set "TMP=%TEMP%"
set "TMPDIR=%TEMP%"
set "HOME=%FY_STATE%\home"
set "USERPROFILE=%HOME%"
set "APPDATA=%HOME%\AppData\Roaming"
set "LOCALAPPDATA=%HOME%\AppData\Local"
set "XDG_CACHE_HOME=%FY_STATE%\cache"
set "XDG_CONFIG_HOME=%HOME%\config"
set "XDG_DATA_HOME=%HOME%\data"
set "PYTHONPYCACHEPREFIX=%FY_STATE%\cache\pycache"
REM 只加载随 Windows 安装的 PowerShell 模块。  
set "PSModulePath=%SystemRoot%\System32\WindowsPowerShell\v1.0\Modules"
set "PIP_CONFIG_FILE=NUL"
for %%D in ("%TEMP%" "%HOME%" "%APPDATA%" "%LOCALAPPDATA%" "%XDG_CACHE_HOME%" "%XDG_CONFIG_HOME%" "%XDG_DATA_HOME%" "%PYTHONPYCACHEPREFIX%") do if not exist "%%~D" mkdir "%%~D"
if not exist "%TEMP%\" exit /b 1
if /i "%~1"=="--prepare" exit /b 0
if not exist "%FY_TC%\python\python.exe" exit /b 1
exit /b 0
