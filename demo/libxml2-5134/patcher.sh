#!/bin/bash

sed -i '3901,4124d' $1 && sed -i "3900r $2" $1

exit 0
