@echo off
rem PARITY TEST BUILD: D2X Raytracer (D2Rsp) from C:\Games\D2sRestore.
rem Deploys only to C:\Games\D2xR3 as D2x-RayTracer-Slikenet1.2.exe (never the real testbenches).
rem Everything below lives only in this process (setlocal). Nothing touches the
rem Windows/user env, global PATH, or the MSYS2 MinGW toolchain used by D1s/D2s.
setlocal
set "ROOT=%~dp0"
set "T=%ROOT%toolchain"
set "PRESET=directx12-win-release"
set "OUT=%ROOT%out\build\%PRESET%\D2Rsp"
set "DEPLOY=C:\Games\D2xR3"
set "EXE=D2x-RayTracer-Slikenet1.2.exe"

rem Minimal PATH: Windows + Git (vcpkg registry) + local cmake/ninja. No mingw64.
set "PATH=%SystemRoot%\System32;%SystemRoot%;%SystemRoot%\System32\WindowsPowerShell\v1.0;C:\Program Files\Git\cmd;%T%\cmake\bin;%T%\ninja"
call "%T%\msvc\setup_x64.bat" || goto :fail

set "VCPKG_ROOT=%T%\vcpkg"
set "VCPKG_DISABLE_METRICS=1"
set "VCPKG_DOWNLOADS=%T%\vcpkg-cache\downloads"
set "VCPKG_DEFAULT_BINARY_CACHE=%T%\vcpkg-cache\binary"
set "X_VCPKG_REGISTRIES_CACHE=%T%\vcpkg-cache\registries"
set "VCPKG_OVERLAY_TRIPLETS=%T%\triplets"
set "VCPKG_DEFAULT_TRIPLET=x64-windows-d2rs"
set "VCPKG_DEFAULT_HOST_TRIPLET=x64-windows-d2rs"

cd /d "%ROOT%"

rem Keep what was tuned in the testbench: newer light settings, render profiles and material
rem files there are pulled back into the source first, so this build ships them and later builds
rem keep them. gamer.vars is owned by the source (it is reset to the shipped one every build).
if exist "%DEPLOY%\lights" robocopy "%DEPLOY%\lights" "%ROOT%D2Rsp\lights" /E /XO /NJH /NJS /NDL /NP /NFL
if errorlevel 8 goto :fail
if exist "%DEPLOY%\assets\render_presets" robocopy "%DEPLOY%\assets\render_presets" "%ROOT%D2Rsp\assets\render_presets" *.vars /XO /XF gamer.vars .vars /NJH /NJS /NDL /NP /NFL
if errorlevel 8 goto :fail
rem The render settings as last adjusted in the game ship as the RTX-X profile (RETHINK 2026-12-06).
if exist "%DEPLOY%\render_settings.vars" copy /Y "%DEPLOY%\render_settings.vars" "%ROOT%D2Rsp\assets\render_presets\RTX-X.vars" >nul
if exist "%DEPLOY%\assets\textures" robocopy "%DEPLOY%\assets\textures" "%ROOT%D2Rsp\assets\textures" *.material /S /XO /NJH /NJS /NDL /NP /NFL
if errorlevel 8 goto :fail
rem Texture images too (RETHINK 2026-12-06: a build never undoes anything done in the game folder).
rem The Basecolors browse copy stays in the testbench only.
if exist "%DEPLOY%\assets\textures" robocopy "%DEPLOY%\assets\textures" "%ROOT%D2Rsp\assets\textures" *_basecolor.png *_emissive.png *_normal.png *_metallic.png *_roughness.png *.dds /S /XO /XD Basecolors /XF "* *" /NJH /NJS /NDL /NP /NFL
if errorlevel 8 goto :fail

cmake --preset %PRESET% -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl -DCMAKE_MAKE_PROGRAM="%T%\ninja\ninja.exe" -DVCPKG_TARGET_TRIPLET=x64-windows-d2rs -DVCPKG_HOST_TRIPLET=x64-windows-d2rs || goto :fail
cmake --build "out\build\%PRESET%" -- -j10 || goto :fail
if not exist "%OUT%\descent2.exe" (
  echo Build completed, but no expected executable was found. 1>&2
  goto :fail
)

taskkill /F /IM %EXE% >nul 2>&1
timeout /t 1 /nobreak >nul
rem Copy game files only; never deletes anything already in the testbench (game data).
robocopy "%OUT%" "%DEPLOY%" /E /NJH /NJS /NDL /NP /XD CMakeFiles /XF *.cmake *.ninja *.obj *.lib *.exp *.ilk descent2.exe *.material
if errorlevel 8 goto :fail
rem Material files: only new ones, or ones newer in the build than in the testbench (/XO), so settings saved in the
rem editor while this build compiles are never overwritten (same as D1).
robocopy "%OUT%\assets\textures" "%DEPLOY%\assets\textures" *.material /S /XO /NJH /NJS /NDL /NP /NFL
if errorlevel 8 goto :fail
robocopy "%ROOT%D2Rsp\lights" "%DEPLOY%\lights" /E /NJH /NJS /NDL /NP /NFL
if errorlevel 8 goto :fail
rem Add-on data that ships with the source (HD menus/fonts/briefing, HUD); the game's own HOG/PIG/HAM are not in it.
if exist "%ROOT%D2Rsp\Data" robocopy "%ROOT%D2Rsp\Data" "%DEPLOY%\Data" *.dxa /NJH /NJS /NDL /NP /NFL
if errorlevel 8 goto :fail
copy /Y "%OUT%\descent2.exe" "%DEPLOY%\%EXE%" >nul || goto :fail
echo Confirm Complete
exit /b 0

:fail
echo D2x-Raytracer parity build FAILED 1>&2
exit /b 1
