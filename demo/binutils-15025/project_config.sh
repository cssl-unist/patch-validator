#!/bin/bash
compile_type=$1

current_dir=`pwd`
# get project and set to corresponding version
#git clone https://github.com/vadz/libtiff.git project
cd project

#sed -i '38a #define DEBUGDIR \"/usr/local/lib/debug\"\n' ./bfd/dwarf2.c

# create build diretory and config
rm -rf klee
mkdir -p klee/install
cd klee

cflags="-g -D__NO_STRING_INLINES  -D_FORTIFY_SOURCE=0 -U__OPTIMIZE__ -lkleeRuntest -lkleeBasic -Wno-everything"
ldflags="-g -D__NO_STRING_INLINES  -D_FORTIFY_SOURCE=0 -U__OPTIMIZE__ -lkleeRuntest -lkleeBasic -Wno-everything"

if [ $compile_type == 'to_bc' ];
then
    # required by wllvm
    export LLVM_COMPILER=clang
    compiler=wllvm
elif [ $compile_type == 'lowfat' ];
then
    compiler=${LOWFAT_CLANG}
    cflags="$cflags -fsanitize=integer-divide-by-zero -fsanitize=lowfat -mllvm -lowfat-debug -mllvm -lowfat-no-check-reads -mllvm -lowfat-no-check-writes -mllvm -lowfat-no-check-memset -mllvm -lowfat-no-check-memcpy -mllvm -lowfat-no-check-escapes -mllvm -lowfat-no-check-fields -mllvm -lowfat-check-whole-access -mllvm -lowfat-no-replace-globals -mllvm -lowfat-no-replace-alloca -mllvm -lowfat-no-replace-malloc -mllvm -lowfat-symbolize -lstlimpl"
    ldflags="$ldflags -lstlimpl"
fi

#CC=$compiler ../configure --disable-shared --enable-static --prefix=`pwd`/install CFLAGS="$cflags"
CC=$compiler ../configure --disable-shared --enable-static --disable-gdb --disable-libdecnumber --disable-readline --disable-sim --prefix=`pwd`/install CFLAGS="$cflags" LDFLAGS="$ldflags"

cd ../..

