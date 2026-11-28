@echo off
rem Instruction translation checker: generate cases with ps2recomp's code generator, run them, compare with
rem check.py's reference model. Needs the ps2recomp tools build (external/ps2recomp/out/tools) and VS 2022.
rem usage: build_and_run.bat [encodings_per_op] [trials_per_case]
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set ROOT=%~dp0..\..
set P2R=%ROOT%\external\ps2recomp
set DEPS=%P2R%\out\tools\_deps
set OUT=%ROOT%\build\insncheck
if not exist "%OUT%" mkdir "%OUT%"
set PER_OP=%1
if "%PER_OP%"=="" set PER_OP=8
set TRIALS=%2
if "%TRIALS%"=="" set TRIALS=24

cl /nologo /EHsc /O2 /std:c++20 /MD /utf-8 /DLIBDWARF_STATIC /Fo"%OUT%\\" /Fe"%OUT%\gen_cases.exe" ^
  /I"%P2R%\ps2xRecomp\include" /I"%P2R%\ps2xRuntime\include" /I"%DEPS%\elfio-src" ^
  /I"%DEPS%\libdwarf-src\src\lib\libdwarf" /I"%DEPS%\fmt-src\include" /I"%DEPS%\toml11-src\include" ^
  /I"%DEPS%\rabbitizer-src\include" /I"%DEPS%\rabbitizer-src\tables" ^
  "%~dp0gen_cases.cpp" /link /LTCG "%P2R%\out\tools\ps2xRecomp\ps2_recomp_lib.lib" ^
  "%P2R%\out\tools\ps2xRecomp\rabbitizer.lib" "%DEPS%\fmt-build\fmt.lib" ^
  "%DEPS%\libdwarf-build\src\lib\libdwarf\dwarf.lib" || exit /b 1

"%OUT%\gen_cases.exe" "%OUT%" %PER_OP% || exit /b 1

rem Same optimisation flags as the game's generated code.
cl /nologo /EHsc /O2 /Ob2 /std:c++20 /MD /bigobj /utf-8 /Fo"%OUT%\\" /Fe"%OUT%\run_cases.exe" ^
  /I"%OUT%" /I"%P2R%\ps2xRuntime\include" /I"%P2R%\ps2xRuntime\src\lib" /I"%P2R%\ps2xIOP\include" ^
  "%~dp0run_cases.cpp" || exit /b 1

"%OUT%\run_cases.exe" "%OUT%\results.bin" %TRIALS% || exit /b 1
python "%~dp0check.py" "%OUT%\results.bin" "%OUT%\cases.txt"
