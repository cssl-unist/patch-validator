#!/bin/bash
cd project
sed -i '978s|if(TIFFjpeg_read_header(sp,FALSE) != JPEG_HEADER_TABLES_ONLY) {|if(1) {|' libtiff/tif_jpeg.c

cd ..
exit 0
