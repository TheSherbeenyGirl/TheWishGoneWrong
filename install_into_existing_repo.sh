#!/usr/bin/env bash
set -euo pipefail
PROJECT_DIR="${1:-$HOME/TheWishGoneWrong}"
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$PROJECT_DIR/src" "$PROJECT_DIR/python"
cp "$HERE/src/model_viewer.cpp" "$PROJECT_DIR/src/model_viewer.cpp"
cp "$HERE/python/phone_sender.py" "$PROJECT_DIR/python/phone_sender.py"
cp "$HERE/python/requirements-phone.txt" "$PROJECT_DIR/python/requirements-phone.txt"
echo "Copied source files into: $PROJECT_DIR"
echo "Your existing CMakeLists.txt, .venv, build/, and assets were not changed."
echo "Read: $HERE/README_ANDROID_REBUILD.md"
