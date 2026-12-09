#!/bin/sh
# 起/停逆向用的两个 MCP 后端（无 GUI）。
#
#   ./mcp-serve.sh start      起 GhidraMCP 后端(8080) + IDA JSON-RPC(13337)
#   ./mcp-serve.sh stop       全停
#   ./mcp-serve.sh status     看端口/进程
#   ./mcp-serve.sh start ghidra|ida   只起一个
#
# 对应关系：
#   GhidraMCP  ← DSH 的 mcp-ghidra 客户端（--ghidra-server http://127.0.0.1:8080/）
#                Xtensa 有反编译，函数 10454 个，用于读音频/协议层逻辑
#   IDA RPC    ← ida-pro-mcp 客户端（--ida-rpc http://127.0.0.1:13337）
#                Xtensa 没有 Hex-Rays，只能反汇编+交叉引用+栈帧，用于核对实参/偏移
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ELF=${ELF:-$HERE/../menghua-app.elf}
VENV=${VENV:-$HOME/.dsh/ghidra-mcp-venv}
LOGS=${LOGS:-/tmp}
WHICH=${2:-all}

# Ghidra 12 需要 JDK 21+，而 java 通常不在 PATH 里。
if [ -z "${JAVA_HOME:-}" ]; then
  for cand in /opt/homebrew/opt/openjdk@21/libexec/openjdk.jdk/Contents/Home \
              /opt/homebrew/opt/openjdk/libexec/openjdk.jdk/Contents/Home; do
    if [ -x "$cand/bin/java" ]; then
      JAVA_HOME=$cand; export JAVA_HOME
      PATH=$JAVA_HOME/bin:$PATH; export PATH
      break
    fi
  done
fi

start_ghidra() {
  if lsof -nP -iTCP:8080 -sTCP:LISTEN >/dev/null 2>&1; then
    echo "ghidra: 8080 已在监听，跳过"
    return
  fi
  echo "ghidra: 起后端（首次会分析约 1 分钟）..."
  nohup "$VENV/bin/python" "$HERE/mcp_ghidra_backend.py" "$ELF" > "$LOGS/ghidra_mcp_backend.log" 2>&1 &
  sleep 3
  echo "ghidra: 日志 $LOGS/ghidra_mcp_backend.log"
}

start_ida() {
  if lsof -nP -iTCP:13337 -sTCP:LISTEN >/dev/null 2>&1; then
    echo "ida: 13337 已被占用（IDA GUI 的 MCP 插件或上一次的后端），跳过"
    return
  fi
  echo "ida: 起 idalib RPC（无 GUI）..."
  nohup "$VENV/bin/python" "$HERE/mcp_ida_rpc.py" "$ELF" 13337 > "$LOGS/ida_mcp_rpc.log" 2>&1 &
  sleep 3
  echo "ida: 日志 $LOGS/ida_mcp_rpc.log"
}

stop_all() {
  pkill -f mcp_ghidra_backend.py || true
  pkill -f mcp_ida_rpc.py || true
  echo "已停"
}

status() {
  for p in 8080 13337; do
    if lsof -nP -iTCP:$p -sTCP:LISTEN >/dev/null 2>&1; then
      echo "port $p: LISTEN"
    else
      echo "port $p: -"
    fi
  done
  ps aux | grep -E "mcp_ghidra_backend|mcp_ida_rpc" | grep -v grep | awk '{print $2, $12}' || true
}

case "${1:-status}" in
  start)
    case "$WHICH" in
      ghidra) start_ghidra ;;
      ida) start_ida ;;
      *) start_ghidra; start_ida ;;
    esac ;;
  stop) stop_all ;;
  status) status ;;
  *) echo "usage: $0 {start [ghidra|ida]|stop|status}" >&2; exit 2 ;;
esac
