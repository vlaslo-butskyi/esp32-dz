#!/bin/sh
# Тести спільного коду ДЗ 6.7 на ПК. Потрібен тільки компілятор C (clang або gcc).
#   ./run.sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
${CC:-cc} -std=c11 -Wall -Wextra -Wpedantic -Werror -I"$here/.." \
  "$here/test_samples.c" "$here/../samples.c" -o "$out/test_samples"
"$out/test_samples"
