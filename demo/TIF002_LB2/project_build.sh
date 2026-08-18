#!/bin/bash
compile_type=$1

subject=tiff_read_rgba_fuzzer
current_dir="$( cd "$(dirname "$0")" ; pwd -P )"

cd project/klee
export LLVM_COMPILER=clang
make -j32 &> /dev/null
make install

# copy target to root dir
#cp install/bin/tiffcrop ../

if [ $compile_type == 'to_bc' ];
then
    FUZZER="`pwd`/../../AFL"
    KLEE_CFLAGS="-lkleeRuntest -lkleeBasic -lhook -L${current_dir}/project_specific_lib/"
    wllvm++ -g -O0 -std=c++11 -I./install/include \
			../contrib/oss-fuzz/tiff_read_rgba_fuzzer.cc -o ./install/bin/tiff_read_rgba_fuzzer \
			./install/lib/libtiffxx.a ./install/lib/libtiff.a -lz -ljpeg -ljbig \
			-Wl,-Bstatic -llzma -Wl,-Bdynamic -L$FUZZER/../out -lrt \
			-l:afl_driver.o -l:afl-llvm-rt.o -lstdc++ $KLEE_CFLAGS

	cp ./install/bin/tiff_read_rgba_fuzzer ../

	cd ../
	extract-bc -l llvm-link tiff_read_rgba_fuzzer
elif [ $compile_type == 'lowfat' ];
then
    FUZZER="`pwd`/../../AFL"
    compiler=${LOWFAT_CLANGXX}
	cflags="-g -D__NO_STRING_INLINES  -D_FORTIFY_SOURCE=0 -U__OPTIMIZE__ -lkleeRuntest -lkleeBasic -I${current_dir}/project_specific_lib/ -lhook -L${current_dir}/project_specific_lib/ -Wno-everything"
	cflags="$cflags -fsanitize=lowfat -mllvm -lowfat-debug -mllvm -lowfat-no-check-memset -mllvm -lowfat-no-check-memcpy -mllvm -lowfat-no-check-escapes -mllvm -lowfat-no-check-fields -mllvm -lowfat-symbolize -lstlimpl"
    $compiler -g -O0 -std=c++11 -I./install/include \
			../contrib/oss-fuzz/tiff_read_rgba_fuzzer.cc -o ./install/bin/tiff_read_rgba_fuzzer \
			./install/lib/libtiffxx.a ./install/lib/libtiff.a -lz -ljpeg -ljbig \
			-Wl,-Bstatic -llzma -Wl,-Bdynamic -L$FUZZER/../out -lrt \
			-l:afl_driver.o -l:afl-llvm-rt.o -lstdc++ $cflags
	
	cp ./install/bin/tiff_read_rgba_fuzzer ../
	cd ../
fi

cd ..
