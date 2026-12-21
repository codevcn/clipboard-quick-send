@echo off
setlocal
chcp 65001 >nul
cd /d "%~dp0"

where node >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Khong tim thay Node.js trong PATH. Vui long cai dat Node.js 22+ roi thu lai.
    pause
    exit /b 1
)

node "%~dp0serve-site.mjs" %*
set "EXIT_CODE=%ERRORLEVEL%"

if not "%EXIT_CODE%"=="0" (
    echo.
    echo [ERROR] Server ket thuc voi ma loi %EXIT_CODE%.
    pause
)

exit /b %EXIT_CODE%
