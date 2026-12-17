#!/usr/bin/env sh
set -eu
if [ ! -f .env ] && [ -f .env.example ]; then
  cp .env.example .env
fi
exec docker compose up --build
