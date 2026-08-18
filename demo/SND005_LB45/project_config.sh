#!/bin/bash
compile_type=$1

current_dir=`pwd`
# get project and set to corresponding version
#git clone https://github.com/vadz/libtiff.git project
cd project
./autogen.sh
#git checkout 0ba5d88 
#sed -i '992s/s = 0/s/' tools/tiffcrop.c

# create build diretory and config
rm -rf klee
mkdir -p klee/install
cd klee

cflags="-g -O0 -D__NO_STRING_INLINES  -D_FORTIFY_SOURCE=0 -U__OPTIMIZE__ -lkleeRuntest -lkleeBasic -I${current_dir}/project_specific_lib/ -lhook -L${current_dir}/project_specific_lib/ -Wno-everything"

if [ $compile_type == 'to_bc' ];
then
    # required by wllvm
    export LLVM_COMPILER=clang
    compiler=wllvm
	compilerXX=wllvm++
elif [ $compile_type == 'lowfat' ];
then
    compiler=${LOWFAT_CLANG}
	compilerXX=${LOWFAT_CLANGXX}
    #cflags="$cflags -fsanitize=lowfat -mllvm -lowfat-debug -mllvm -lowfat-no-check-memset -mllvm -lowfat-no-check-memcpy -mllvm -lowfat-no-check-escapes -mllvm -lowfat-no-check-fields -mllvm -lowfat-symbolize -lstlimpl"
    cflags="$cflags -fsanitize=lowfat -mllvm -lowfat-debug -mllvm -lowfat-no-check-memset -mllvm -lowfat-no-check-escapes -mllvm -lowfat-no-check-fields -mllvm -lowfat-symbolize -lstlimpl"
fi

#../autogen.sh
CC=$compiler CXX=$compilerXX ../configure --prefix=`pwd`/install CFLAGS="$cflags" CXXFLAGS="$cflags" --disable-shared --enable-ossfuzzers

cd ../..


