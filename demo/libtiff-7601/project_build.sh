#!/bin/bash
compile_type=$1

subject=tiffcp
current_dir="$( cd "$(dirname "$0")" ; pwd -P )"

cd project/klee
export LLVM_COMPILER=clang
if [ $compile_type == 'to_bc' ];
then
    sed -i '978s|if(TIFFjpeg_read_header(sp,FALSE) != JPEG_HEADER_TABLES_ONLY) {|if(1) {|' ../libtiff/tif_jpeg.c
fi

make -j32 &> /dev/null
make install

# copy target to root dir
cp install/bin/tiffcp ../
#cp tools/${subject} ../

if [ $compile_type == 'to_bc' ];
then
    #cd ../
	#extract-bc ${subject}

    export LIBRARY_PATH=:$LIBRARY_PATH
    cd tools
    KLEE_CFLAGS="-lkleeRuntest -lkleeBasic -lhook -L${current_dir}/project_specific_lib/"
    #PROJECT_CFALGS="../libtiff/.libs/libtiff.a ../port/.libs/libport.a -llzma -lz -lm -ljpeg -ljbig"
    PROJECT_CFALGS="../libtiff/.libs/libtiff.a ../port/.libs/libport.a ../../../libjpeg-turbo/install/lib/libjpeg.a -llzma -lz -lm -ljbig"
    wllvm -ggdb3 -Wall -W -o ${subject} ${subject}.o ${PROJECT_CFALGS} ${KLEE_CFLAGS} -Wl,-rpath
    extract-bc -l llvm-link ${subject}

    cd ../..
    # copy target bc to root dir
    cp klee/tools/${subject}.bc .
fi

cd ..
