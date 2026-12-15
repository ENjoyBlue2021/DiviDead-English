#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
if [[ ! -x build/dividead ]]; then
    echo "Binary build/dividead not found — building..."
    make -C engine
fi
exec ./build/dividead runtime
