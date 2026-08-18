#!/bin/bash

sed -i '230,262d' $1 && sed -i "229r $2" $1

exit 0
