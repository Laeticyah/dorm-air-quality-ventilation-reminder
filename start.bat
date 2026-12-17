@echo off
setlocal
if not exist .env (
  if exist .env.example copy /Y .env.example .env >nul
)
docker compose up --build
endlocal
