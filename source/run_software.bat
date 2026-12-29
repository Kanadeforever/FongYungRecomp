@echo off
setlocal
"%SystemRoot%\System32\chcp.com" 65001 >nul
REM 仅供缺少硬件 Vulkan 驱动的开发机测试，设置只对本次启动生效。  
REM 从系统安装的 WebView2 版本目录查找软件驱动，不复制或分发第三方文件。  
set "VK_DRIVER_FILES="
for /d %%D in ("%ProgramFiles(x86)%\Microsoft\EdgeWebView\Application\*") do (
    if exist "%%~fD\vk_swiftshader_icd.json" if exist "%%~fD\vk_swiftshader.dll" set "VK_DRIVER_FILES=%%~fD\vk_swiftshader_icd.json"
)
if not defined VK_DRIVER_FILES (
    echo 未找到 WebView2 的 SwiftShader，无法使用软件渲染测试。  
    exit /b 1
)
echo 使用 SwiftShader 软件渲染，仅用于功能验证。  
call "%~dp0run_game.bat" %*
exit /b %errorlevel%
