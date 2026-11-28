@echo off
rem Builds vu1replay against the runtime library of the dev game build (build/game-dev), so it runs exactly the
rem VU1 interpreter the game uses. Run after building the game.
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set ROOT=%~dp0..\..
set P2R=%ROOT%\external\ps2recomp
set OUT=%ROOT%\build\vu1replay
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /EHsc /O2 /Ob2 /Zi /std:c++20 /MD /utf-8 /arch:AVX2 /DPS2_RUNTIME_LOGS=1 /DPS2X_ENABLE_IOP_RPC_TRACE=0 ^
  /Fo"%OUT%\\" /Fd"%OUT%\vu1replay.pdb" /Fe"%OUT%\vu1replay.exe" ^
  /I"%P2R%\ps2xRuntime\include" /I"%P2R%\ps2xRuntime\src\lib" /I"%P2R%\ps2xIOP\include" ^
  "%~dp0vu1replay.cpp" "%ROOT%\build\game-dev\ps2xRuntime\ps2_runtime.lib" "%ROOT%\build\game-dev\ps2xIOP\ps2_iop.lib" ^
  "%ROOT%\build\game-dev\_deps\raylib-build\raylib\raylib.lib" ^
  "%ROOT%\build\game-dev\ThirdParty\ffmpeg-prefix\src\ffmpeg_external\bin\avcodec.lib" ^
  "%ROOT%\build\game-dev\ThirdParty\ffmpeg-prefix\src\ffmpeg_external\bin\avformat.lib" ^
  "%ROOT%\build\game-dev\ThirdParty\ffmpeg-prefix\src\ffmpeg_external\bin\avutil.lib" ^
  "%ROOT%\build\game-dev\ThirdParty\ffmpeg-prefix\src\ffmpeg_external\bin\swresample.lib" ^
  "%ROOT%\build\game-dev\ThirdParty\ffmpeg-prefix\src\ffmpeg_external\bin\swscale.lib" ^
  gdi32.lib user32.lib shell32.lib winmm.lib opengl32.lib advapi32.lib ole32.lib || exit /b 1
rem The FFmpeg DLLs the runtime library links against.
copy /y "%ROOT%\build\game-dev\ThirdParty\ffmpeg-prefix\src\ffmpeg_external\bin\*.dll" "%OUT%\" >nul || exit /b 1
echo built %OUT%\vu1replay.exe
