#!/bin/sh
# Host tests for the gaokun3 keys driver.  No hardware, no cross compiler.
set -eu
cd "$(dirname "$0")"

cc -std=c99 -Wall -Wextra -Werror -I.. -I stubs \
  gaokun_keys_test.c -o gaokun_keys_test
./gaokun_keys_test
rm -f gaokun_keys_test
