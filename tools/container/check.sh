#!/usr/bin/env bash
set -e
"$GCCE-gcc" --version | head -1
test -x "$E2E" && echo "elf2e32_next ok"
test -f "$ENSYMBLE" && echo "ensymble ok"
echo "toolchain ok"
