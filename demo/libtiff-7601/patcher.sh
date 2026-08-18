#!/bin/bash

sed -i '1576,1738d' $1 && sed -i "1575r $2" $1

exit 0
