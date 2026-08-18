export PATH=$HOME/patch-validator/src/klee/build/bin:$PATH

if [ -z "$LIBRARY_PATH" ]; then
    export LIBRARY_PATH=$HOME/patch-validator/src/klee/build/lib
else
    export LIBRARY_PATH=$LIBRARY_PATH:$HOME/patch-validator/src/klee/build/lib
fi

if [ -z "$LD_LIBRARY_PATH" ]; then
    export LD_LIBRARY_PATH=$HOME/patch-validator/src/klee/build/lib
else
    export LD_LIBRARY_PATH=$LD_LIBRARY_PATH:$HOME/patch-validator/src/klee/build/lib
fi

if [ -z "$C_INCLUDE_PATH" ]; then
    export C_INCLUDE_PATH=$HOME/patch-validator/src/klee/include
else
    export C_INCLUDE_PATH=${C_INCLUDE_PATH}:$HOME/patch-validator/src/klee/include
fi


if [ -z "$CPLUS_INCLUDE_PATH" ]; then
    export CPLUS_INCLUDE_PATH=$HOME/patch-validator/src/klee/include
else
    export CPLUS_INCLUDE_PATH=${CPLUS_INCLUDE_PATH}:$HOME/patch-validator/src/klee/include
fi

export LIBRARY_PATH=$LIBRARY_PATH:$HOME/patch-validator/src/sanitizer/LowFat/llvm-4.0.0.src/projects/compiler-rt/lib/lowfat/
export LD_LIBRARY_PATH=$LD_LIBRARY_PATH:$HOME/patch-validator/src/sanitizer/LowFat/llvm-4.0.0.src/projects/compiler-rt/lib/lowfat/

export LOWFAT_CLANG=$HOME/patch-validator/src/sanitizer/LowFat/build/bin/clang
export LOWFAT_CLANGXX=$HOME/patch-validator/src/sanitizer/LowFat/build/bin/clang++
export LLVM_HOME=/usr/bin
