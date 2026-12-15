@echo off
setlocal
pushd "%~dp0"
if errorlevel 1 goto :no_folder

py -3 -c "import sys; sys.exit(sys.version_info < (3, 8))" >nul 2>&1
if not errorlevel 1 goto :run_py

python -c "import sys; sys.exit(sys.version_info < (3, 8))" >nul 2>&1
if not errorlevel 1 goto :run_python

echo Install Python 3.8 or later and make py or python available on PATH. 1>&2
set "status=1"
goto :finish

:run_py
py -3 workspace\configure_allocator.py %*
set "status=%errorlevel%"
goto :finish

:run_python
python workspace\configure_allocator.py %*
set "status=%errorlevel%"

:finish
popd
if not "%status%"=="0" pause
exit /b %status%

:no_folder
echo Could not open the CoreApp folder. 1>&2
pause
exit /b 1
