#!/bin/bash
compile_type=$1

subject=tiff2ps
current_dir="$( cd "$(dirname "$0")" ; pwd -P )"

cd project/klee
export LLVM_COMPILER=clang
/usr/local/bin/bear make -j`nproc` &> /dev/null
make install

# copy target to root dir
cp install/bin/${subject} ../

if [ $compile_type == 'to_bc' ];
then

    cd ../
    extract-bc ${subject}

    #cd tools
    #KLEE_CFLAGS="-lkleeRuntest -lkleeBasic -lhook -L${current_dir}/project_specific_lib/"
    #PROJECT_CFALGS="../libtiff/.libs/libtiff.a ../port/.libs/libport.a -llzma -lz -lm -ljpeg -ljbig"
    #wllvm -ggdb3 -Wall -W -o ${subject} ${subject}.o ${PROJECT_CFALGS} ${KLEE_CFLAGS} -Wl,-rpath
    #extract-bc -l /usr/local/bin/llvm-link ${subject}

    #cd ../..
    # copy target bc to root dir
    #cp klee/tools/${subject}.bc .
fi

cd ..
