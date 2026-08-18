#!/bin/bash
compile_type=$1

current_dir=`pwd`
# get project and set to corresponding version
#git clone https://github.com/vadz/libtiff.git project
cd project
#./autogen.sh
#git checkout 0ba5d88 
#sed -i '992s/s = 0/s/' tools/tiffcrop.c

# create build diretory and config
rm -rf klee
mkdir -p klee/install
cd klee

cflags="-g -D__NO_STRING_INLINES  -D_FORTIFY_SOURCE=0 -U__OPTIMIZE__ -lkleeRuntest -lkleeBasic -I${current_dir}/project_specific_lib/ -lhook -L${current_dir}/project_specific_lib/ -Wno-everything"

if [ $compile_type == 'to_bc' ];
then
    # required by wllvm
    export LLVM_COMPILER=clang
    compiler=wllvm
elif [ $compile_type == 'lowfat' ];
then
    compiler=${LOWFAT_CLANG}
    cflags="$cflags -fsanitize=lowfat -mllvm -lowfat-debug -mllvm -lowfat-no-check-memset -mllvm -lowfat-no-check-memcpy -mllvm -lowfat-no-check-escapes -mllvm -lowfat-no-check-fields -mllvm -lowfat-symbolize -lstlimpl"
elif [ $compile_type == 'taint' ];
then
    compiler=/home/host/tools/llvm/bin/clang
    cflags="$cflags -fsanitize=dataflow -mllvm -dfsan-abilist=${current_dir}/dfsan_abilist.txt -L${current_dir}/project_specific_lib/ -lpv_rt -L/home/host/tools/llvm/lib/clang/12.0.1/lib/linux -lclang_rt.dfsan-x86_64 -Wl,--wrap=memcpy -Wl,--wrap=memmove -Wl,--wrap=memset -Wl,--wrap=bsearch -Wl,--wrap=realloc -Wl,--wrap=getopt -Wl,--wrap=vfprintf"
fi

CC=$compiler ../configure --disable-shared --enable-static --prefix=`pwd`/install CFLAGS="$cflags"

cd ../..


