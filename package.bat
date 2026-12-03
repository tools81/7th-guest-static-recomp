@echo off
rem Build the portable zip and the installer into dist\ (see tools\package.ps1).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\package.ps1" %*
