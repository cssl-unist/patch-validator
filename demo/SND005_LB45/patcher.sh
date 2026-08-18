#!/bin/bash

sed -i '953,1098d' $1 && sed -i "952r $2" $1

exit 0
