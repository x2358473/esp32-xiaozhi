#!/bin/sh
# 批量反编译 Xtensa 固件里的函数（Ghidra headless）。
# 用法: ./dec.sh <firmware.elf> 0x4200c96c [0x42032414 ...]
# 依赖: Ghidra >= 11，需自带的 Xtensa 处理器模块（Ghidra/Processors/Xtensa/xtensa_le.sla）。
# 覆盖安装路径: GHIDRA=/path/to/ghidra_12.x_PUBLIC ./dec.sh ...
set -eu

if [ -z "${GHIDRA:-}" ]; then
  for cand in "$HOME/Applications"/ghidra_*_PUBLIC /Applications/ghidra_*_PUBLIC; do
    [ -x "$cand/support/analyzeHeadless" ] && GHIDRA=$cand && break
  done
fi
if [ -z "${GHIDRA:-}" ] || [ ! -x "$GHIDRA/support/analyzeHeadless" ]; then
  echo "找不到 Ghidra：设置 GHIDRA=/path/to/ghidra_XX_PUBLIC 后再跑" >&2
  exit 1
fi
# Ghidra 12 要 JDK 21+，但 java 常常不在 PATH 里（Homebrew 装的那种）。
if [ -z "${JAVA_HOME:-}" ]; then
  for cand in /opt/homebrew/opt/openjdk@21/libexec/openjdk.jdk/Contents/Home \
              /opt/homebrew/opt/openjdk/libexec/openjdk.jdk/Contents/Home; do
    [ -x "$cand/bin/java" ] && JAVA_HOME=$cand && export JAVA_HOME && \
      PATH=$JAVA_HOME/bin:$PATH && export PATH && break
  done
fi

ELF=${1:?usage: dec.sh <elf> <addr> [addr...]}
shift
PROJ=$(mktemp -d)
trap 'rm -rf "$PROJ"' EXIT
"$GHIDRA/support/analyzeHeadless" "$PROJ" proj -import "$ELF" \
  -processor "Xtensa:LE:32:default" \
  -scriptPath "$(dirname "$0")" \
  -postScript Dec2.java "$@" \
  -deleteProject
