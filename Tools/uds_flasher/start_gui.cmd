@echo off
cd /d "%~dp0"
where pyw >nul 2>nul
if %errorlevel%==0 (
  start "" pyw -3 "%~dp0uds_flasher_gui.py"
  exit /b 0
)
where pythonw >nul 2>nul
if %errorlevel%==0 (
  start "" pythonw "%~dp0uds_flasher_gui.py"
  exit /b 0
)
where python >nul 2>nul
if %errorlevel%==0 (
  python "%~dp0uds_flasher_gui.py"
  exit /b %errorlevel%
)
echo Python 3 with Tkinter is required.
pause
exit /b 1
