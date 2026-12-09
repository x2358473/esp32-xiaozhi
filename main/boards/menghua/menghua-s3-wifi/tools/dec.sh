#!/bin/sh
# 批量反编译 Xtensa 固件里的函数（Ghidra headless）。
# 用法: ./dec.sh <firmware.elf> 0x4200c96c [0x42032414 ...]
# 依赖: Ghidra >= 11，需自带的 Xtensa 处理器模块（Ghidra/Processors/Xtensa/xtensa_le.sla）。
set -eu
GHIDRA=${GHIDRA:-$HOME/Applications/ghidra_12.1.4_PUBLIC}
ELF=${1:?usage: dec.sh <elf> <addr> [addr...]}
shift
PROJ=$(mktemp -d)
trap 'rm -rf "$PROJ"' EXIT
"$GHIDRA/support/analyzeHeadless" "$PROJ" proj -import "$ELF" \
  -processor "Xtensa:LE:32:default" \
  -scriptPath "$(dirname "$0")" \
  -postScript Dec2.java "$@" \
  -deleteProject
