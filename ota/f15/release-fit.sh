#!/bin/bash
set -euo pipefail
sed -e 's|build/f14|build/f15|g' -e 's/f14-1/f15-1/g' -e 's/else "ab"/else "a"/' ota/f14/fit.py |python3 -
