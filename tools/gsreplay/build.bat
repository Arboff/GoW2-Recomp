@echo off
rem Builds gsreplay against the runtime library of the dev game build (build/game-dev), so it replays with
rem exactly the renderer the game uses. Run after building the game.
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set ROOT=%~dp0..\..
set P2R=%ROOT%\external\ps2recomp
set OUT=%ROOT%\build\gsreplay
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /EHsc /O2 /Ob2 /Zi /std:c++20 /MD /utf-8 /arch:AVX2 /DPS2_RUNTIME_LOGS=1 /DPS2X_ENABLE_IOP_RPC_TRACE=0 ^
  /Fo"%OUT%\\" /Fd"%OUT%\gsreplay.pdb" /Fe"%OUT%\gsreplay.exe" ^
  /I"%P2R%\ps2xRuntime\include" /I"%P2R%\ps2xRuntime\src\lib" /I"%P2R%\ps2xIOP\include" ^
  "%~dp0gsreplay.cpp" "%ROOT%\build\game-dev\ps2xRuntime\ps2_runtime.lib" || exit /b 1
echo built %OUT%\gsreplay.exe
