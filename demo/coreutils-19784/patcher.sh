#!/bin/bash

sed -i '172,227d' $1 && sed -i "171r $2" $1

exit 0
