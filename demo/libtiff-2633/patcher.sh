#!/bin/bash

sed -i '2437,2498d' $1 && sed -i "2436r $2" $1

exit 0
