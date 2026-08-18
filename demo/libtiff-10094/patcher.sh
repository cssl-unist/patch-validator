#!/bin/bash

sed -i '2788,3231d' $1 && sed -i "2787r $2" $1

exit 0
