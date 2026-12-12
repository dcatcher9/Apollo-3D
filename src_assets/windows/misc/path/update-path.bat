@echo off
setlocal DisableDelayedExpansion
rem Compatibility entry point for existing manual setup scripts.
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0update-path.ps1" -Action "%~1"
exit /b %errorlevel%
