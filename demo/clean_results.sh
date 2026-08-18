#!/bin/bash
# Remove all C3Validate "result" folders under patch-validator/demo
set -e

cd "$(dirname "$0")"

for d in */result; do
    if [ -d "$d" ]; then
        echo "Removing $d"
        rm -rf "$d"
    fi
done
