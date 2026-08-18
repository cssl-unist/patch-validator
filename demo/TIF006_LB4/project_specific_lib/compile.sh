/home/host/tools/llvm/bin/clang -O2 -g -fPIC -fno-sanitize=dataflow -I. -c ./pv_rt.c -o pv_rt.o
ar rcs libpv_rt.a ./pv_rt.o
