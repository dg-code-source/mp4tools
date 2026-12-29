#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
mkdir -p "$ROOT/build" "$ROOT/web"

echo "==> Building WebAssembly module: web/mp4split.wasm"
clang --target=wasm32 -O2 -Wall -Wextra -Werror \
  -nostdlib -fno-builtin -fvisibility=hidden \
  -c "$ROOT/src/mp4split.c" -o "$ROOT/build/mp4split.wasm.o"

wasm-ld --no-entry --export-dynamic --gc-sections --strip-all \
  --initial-memory=1048576 --max-memory=536870912 \
  "$ROOT/build/mp4split.wasm.o" -o "$ROOT/web/mp4split.wasm"

ls -lh "$ROOT/web/mp4split.wasm"

if [[ "${1:-}" == "--cli" || "${1:-}" == "--all" ]]; then
  echo "==> Building native CLI test harness (with ASan/UBSan): build/mp4split_cli"
  clang -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$ROOT/src/mp4split.c" "$ROOT/src/cli_test.c" -o "$ROOT/build/mp4split_cli"
elif [[ "${1:-}" == "--cli-release" ]]; then
  echo "==> Building native CLI test harness (release): build/mp4split_cli"
  clang -O2 -Wall -Wextra -Werror \
    "$ROOT/src/mp4split.c" "$ROOT/src/cli_test.c" -o "$ROOT/build/mp4split_cli"
fi
