#!/bin/sh
# Compiles ext/web.c into one object when it is missing or older than its sources, and prints the object's
# path and the libraries it needs for the linker. Runs at link time through `LibWeb`'s `@[Link]`; set CC to
# choose the compiler.
set -eu

ext=$(cd "$(dirname "$0")" && pwd)
object=$ext/web.o
packages="wpe-webkit-2.0 wpe-platform-2.0 egl libdrm"

if [ ! -f "$object" ] || [ "$ext/web.c" -nt "$object" ] || [ "$ext/build.sh" -nt "$object" ]; then
  temporary=$object.$$
  trap 'rm -f "$temporary"' EXIT
  ${CC:-cc} -c -O2 -std=gnu11 -fPIC -fvisibility=hidden -Wall -Wextra $(pkg-config --cflags $packages) \
    "$ext/web.c" -o "$temporary" >&2
  mv -f "$temporary" "$object"
fi

printf '%s %s -lpthread\n' "$object" "$(pkg-config --libs $packages)"
