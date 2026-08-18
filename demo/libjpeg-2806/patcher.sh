#!/bin/bash

sed -i '301,371d' $1 && sed -i "300r $2" $1

exit 0
