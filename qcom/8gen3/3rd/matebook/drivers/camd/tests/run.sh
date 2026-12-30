#!/bin/sh
# Host tests for the gaokun3 camd helper.  No hardware, no cross compiler.
set -eu
cd "$(dirname "$0")"

cc -std=c99 -Wall -Wextra -Werror -O2 ../raw10.c raw10_test.c -o raw10_test
./raw10_test
rm -f raw10_test
