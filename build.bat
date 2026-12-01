@echo off
rem Local Windows build with the MSVC Build Tools: plugin + tests.
rem Usage: build.bat [XPLANE_DIR]   (with XPLANE_DIR, also installs the plugin there)
setlocal
set HERE=%~dp0
if not exist "%HERE%sdk\SDK\CHeaders" (
  python "%HERE%tools\fetch_sdk.py" "%HERE%sdk" || exit /b 1
)
set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -products * -latest -property installationPath`) do set VS=%%i
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
where cmake >nul 2>nul || set "PATH=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%PATH%"
if not exist "%HERE%build" mkdir "%HERE%build"
rem the old -H/-B spelling, so the CMake in VS 2017 Build Tools (3.12) works too
cmake -H"%HERE%." -B"%HERE%build" -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DXPSDK="%HERE%sdk\SDK" || exit /b 1
cmake --build "%HERE%build" || exit /b 1
pushd "%HERE%build" && ctest --output-on-failure & popd
if not "%~1"=="" (
  if not exist "%~1\Resources\plugins\xplane-fpl-bridge\64" mkdir "%~1\Resources\plugins\xplane-fpl-bridge\64"
  copy /y "%HERE%build\xplane-fpl-bridge\64\win.xpl" "%~1\Resources\plugins\xplane-fpl-bridge\64\win.xpl" >nul
  if not exist "%~1\Resources\plugins\xplane-fpl-bridge\config.txt" copy /y "%HERE%dist\config.txt" "%~1\Resources\plugins\xplane-fpl-bridge\config.txt" >nul
  echo installed to %~1\Resources\plugins\xplane-fpl-bridge
)
