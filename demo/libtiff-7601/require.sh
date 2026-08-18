# ====== 설정 ======
PREFIX=${PREFIX:-$PWD/libjpeg-turbo-artifacts}    # 산출물 경로
JOBS=${JOBS:-"$(nproc)"}

# ====== 사전 체크 ======
need() { command -v "$1" >/dev/null 2>&1 || { echo "ERROR: $1 not found"; exit 1; }; }
need git
need cmake
need make
need wllvm
need extract-bc
need llvm-nm

# wllvm이 사용할 컴파일러 지정 (clang 권장)
#export LLVM_COMPILER=${LLVM_COMPILER:-clang}
export LLVM_COMPILER=clang
export CC=wllvm
export CXX=wllvm++

# ====== clone ======
#rm -rf libjpeg-turbo
#git clone https://github.com/libjpeg-turbo/libjpeg-turbo.git
cd libjpeg-turbo
#git checkout 2.1.1

# ====== build (cmake) ======
rm -rf build install
mkdir -p build install
cd build

cmake .. \
  -G "Unix Makefiles" \
  -DWITH_SIMD=0 \
  -DENABLE_SHARED=0 \
  -DWITH_JPEG8=1 \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PWD/../install"

make -j"${JOBS}"
make install

cd ..

# ====== 비트코드 추출 (.a에서 추출) ======
OUTDIR="$PREFIX"
mkdir -p "$OUTDIR"
echo "[*] extract-bc from: $(pwd)/install/lib/libjpeg.a"
extract-bc "$(pwd)/install/lib/libjpeg.a" -o "$OUTDIR/libjpeg.bc"

# ====== 산출물 요약 ======
echo
echo "==== DONE ===="
echo "BC  : $OUTDIR/libjpeg.bc"
echo "HDR : $(pwd)/install/include"
echo "LIB : $(pwd)/install/lib/libjpeg.a"
echo
echo "[quick check] defined symbols sample:"
llvm-nm -defined-only "$OUTDIR/libjpeg.bc" | head -n 20 || true

echo
echo "Next step (예시):"
echo "  # tiffcp.bc와 링크하려면:"
echo "  # llvm-link tiffcp.bc $OUTDIR/libjpeg.bc -o whole.bc"
echo

