#!/bin/bash
set -e
cd "$(dirname "$0")"
if [ ! -x .venv/bin/python ]; then
  python3 -m venv .venv
fi
.venv/bin/python -c "import mbedtls" 2>/dev/null || .venv/bin/python -m pip install --disable-pip-version-check -r requirements.txt
exec .venv/bin/python hue_ambilight.py "$@"
