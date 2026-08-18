#!/bin/bash

sed -i '517,563d' $1 && sed -i "516r $2" $1

exit 0
