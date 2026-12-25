@echo off
python "%~dp0tools\import_app.py" %*
if errorlevel 1 pause
