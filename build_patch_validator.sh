#!/bin/bash
# =============================================================================
# patch-validator in-container build script
#   - Assumes it is run as the host user
#   - System packages (apt) are already installed in the root layer of the Dockerfile
#   - This only performs source compilation (LowFat -> klee-uclibc -> klee -> main)
# =============================================================================
#set -euo pipefail

PV_ROOT=/home/host/patch-validator
cd "$PV_ROOT"

echo "==================================================================="
echo "[1/4] Build LowFat sanitizer"
echo "==================================================================="
pushd src/sanitizer/LowFat
./build.sh
popd

echo "==================================================================="
echo "[2/4] Build klee-uclibc"
echo "==================================================================="
pushd klee-uclibc
./configure --make-llvm-lib
make -j"$(nproc)"
popd

echo "==================================================================="
echo "[3/4] Build klee"
echo "==================================================================="
pushd src/klee
mkdir -p build
cd build
cmake .. \
    -DENABLE_KLEE_UCLIBC="ON" \
    -DENABLE_POSIX_RUNTIME="ON" \
    -DENABLE_SYSTEM_TESTS="OFF" \
    -DKLEE_UCLIBC_PATH="$PV_ROOT/klee-uclibc"
make -j"$(nproc)"
popd

echo "==================================================================="
echo "[4/4] Build patch-validator (main)"
echo "==================================================================="
# cmake/make need the PATH / LIBRARY_PATH etc. set by setup.sh,
# so source it in the same shell before building.
source setup.sh
mkdir -p build
cd build
cmake \
    -DCMAKE_C_COMPILER=clang-6.0 \
    -DCMAKE_CXX_COMPILER=clang++-6.0 \
    ../src
make -j"$(nproc)"
cd "$PV_ROOT"

echo "==================================================================="
echo "[python] install python helper packages (user-level)"
echo "==================================================================="
# Install Python packages needed at runtime (wllvm, z3, coloredlogs, etc.)
python3 -m pip install --upgrade pip
python3 -m pip install coloredlogs wllvm z3-solver
# python2 side (in case some scripts use py2)
python  -m pip install coloredlogs || true

echo "==================================================================="
echo "Build finished successfully."
echo "==================================================================="

