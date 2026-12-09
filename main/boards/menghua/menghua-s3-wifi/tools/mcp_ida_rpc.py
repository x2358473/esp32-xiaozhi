"""Serve an IDA database to the ida-pro-mcp client over the plugin's JSON-RPC port.

Runs under idalib (no IDA GUI, no GUI license seat needed).

Two constraints shape this script:
  * Hex-Rays has no Xtensa decompiler, so `decompile_*` endpoints fail on ESP32-S3
    firmware; disassembly / xrefs / strings / structures endpoints work.
  * The plugin's read/write helpers use ida_kernwin.execute_sync, which needs the
    request to be dispatched from IDA's main thread. idalib has no message pump, so
    the HTTP loop must run *on* the main thread (serve_forever below) instead of the
    plugin's helper thread, otherwise every request blocks forever.

Usage: python3 ida-mcp-serve.py [DATABASE] [PORT]
"""
import importlib.util
import sys
import time
from pathlib import Path

import idapro

PLUGIN = Path(
    "/Users/luobo/.dsh/ghidra-mcp-venv/lib/python3.11/site-packages/ida_pro_mcp/mcp-plugin.py"
)
DEFAULT_DB = "/Volumes/Data/Gitea/esp32-xiaozhi/main/boards/menghua/menghua-app.elf"


def main() -> int:
    db = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_DB
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 13337

    print(f"opening database: {db}", flush=True)
    t0 = time.time()
    if idapro.open_database(db, run_auto_analysis=True) != 0:
        print("open_database failed", flush=True)
        return 1
    print(f"analysis done in {time.time() - t0:.1f}s", flush=True)

    spec = importlib.util.spec_from_file_location("idamcp_plugin", PLUGIN)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)

    # Headless idalib has no Qt: the plugin's is_window_active() imports PyQt5 and raises
    # NotImplementedError (not ImportError, so its own guard misses it). Two endpoints call
    # it only to decide whether to move the UI cursor, so report "no window".
    mod.is_window_active = lambda: False
    # The plugin's HTTPServer disables SO_REUSEADDR, which makes a restart fail for the
    # full TCP TIME_WAIT window after the previous run was killed.
    mod.MCPHTTPServer.allow_reuse_address = True

    server = mod.Server.__new__(mod.Server)
    server.server = None
    server.server_thread = None
    server.running = True
    httpd = mod.MCPHTTPServer((mod.Server.HOST, port), mod.JSONRPCRequestHandler)
    server.server = httpd
    print(f"[ida] JSON-RPC served on http://{mod.Server.HOST}:{port}/mcp", flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()
        idapro.close_database(False)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
