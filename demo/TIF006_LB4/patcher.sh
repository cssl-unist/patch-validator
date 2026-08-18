#!/bin/bash
# Need to be modifyed
sed -i '1257,1284d' $1 && sed -i "1256r $2" $1

exit 0
