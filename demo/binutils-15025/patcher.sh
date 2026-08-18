#!/bin/bash

sed -i '2035,2486d' $1 && sed -i "2034r $2" $1

exit 0
