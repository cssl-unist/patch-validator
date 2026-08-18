#!/bin/bash

sed -i '802,855d' $1 && sed -i "801r $2" $1

exit 0
