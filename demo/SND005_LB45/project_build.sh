#!/bin/bash
compile_type=$1

subject=sndfile_fuzzer
current_dir="$( cd "$(dirname "$0")" ; pwd -P )"

cd project/klee
export LLVM_COMPILER=clang
make clean
make -j`nproc` ossfuzz/sndfile_fuzzer &> /dev/null
#make install

# copy target to root dir
cp ossfuzz/sndfile_fuzzer ../

if [ $compile_type == 'to_bc' ];
then
	cd ../
	extract-bc -l llvm-link sndfile_fuzzer
fi

cd ..
