#!/usr/bin/env python3
"""Serve one binary to the GhidraMCP backend on 127.0.0.1:8080 in headless mode.

Why this exists: the DSH ghidra MCP client is configured for GUI mode
(--ghidra-server http://127.0.0.1:8080/). The bundled ghidra_mcp CLI's --headless
mode always binds port 0, so the client cannot find it. This script reproduces that
launcher, but serves on a fixed port so the already-configured MCP client works
without touching Ghidra's GUI.

Usage:
    python3 serve_8080.py [BINARY] [--port 8080] [--project DIR] [--fresh]

Notes:
  * Project is kept on disk, so a restart reuses the analyzed database.
  * --fresh wipes the project dir first (use when the ELF changed).
"""
from __future__ import annotations

import argparse
import os
import shutil
import sys
import time
from pathlib import Path

GHIDRA_INSTALL = Path("/Applications/ghidra_12.2_PUBLIC")
# NOTE: a dotted path element (e.g. ".dsh") is rejected by ProjectLocator, so keep this
# project directory dot-free.
DEFAULT_PROJECT = Path.home() / "ghidra-projects/menghua"
DEFAULT_BINARY = Path(
    "/Volumes/Data/Gitea/esp32-xiaozhi/main/boards/menghua/menghua-app.elf"
)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("binary", nargs="?", default=str(DEFAULT_BINARY))
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--project", default=str(DEFAULT_PROJECT))
    ap.add_argument("--fresh", action="store_true")
    args = ap.parse_args()

    binary = Path(args.binary).expanduser().resolve()
    project_dir = Path(args.project).expanduser().resolve()
    if not binary.is_file():
        print(f"binary not found: {binary}", file=sys.stderr)
        return 2
    if args.fresh and project_dir.exists():
        shutil.rmtree(project_dir)
    project_dir.mkdir(parents=True, exist_ok=True)

    os.environ.setdefault("GHIDRA_INSTALL_DIR", str(GHIDRA_INSTALL))

    from pyghidra.launcher import HeadlessPyGhidraLauncher

    launcher = HeadlessPyGhidraLauncher(install_dir=GHIDRA_INSTALL)
    launcher.start()
    print("JVM started", flush=True)

    import jpype
    import pyghidra
    from ghidra.program.util import GhidraProgramUtilities
    from ghidra.util.task import TaskMonitor, TaskMonitorAdapter

    backend_cls = jpype.JClass("com.lauriewired.ghidramcp.headless.HeadlessBackend")

    project = pyghidra.open_project(str(project_dir), "menghua", create=True)
    program_path = "/" + binary.name
    imported = False
    if project.getProjectData().getFile(program_path) is None:
        print(f"importing {binary}", flush=True)
        loader = pyghidra.program_loader().project(project).source(str(binary))
        loader = loader.name(binary.name)
        results = loader.load()
        try:
            program_path = results.getPrimary().save(TaskMonitor.DUMMY).getPathname()
        finally:
            results.close()
        imported = True
    else:
        print(f"reusing {program_path}", flush=True)

    program, consumer = pyghidra.consume_program(project, program_path)

    if imported or not GhidraProgramUtilities.isAnalyzed(program):
        print("analyzing (a few minutes on a 7 MB Xtensa image)", flush=True)
        monitor = TaskMonitorAdapter(True)
        pyghidra.analyze(program, monitor)
        print("analysis done", flush=True)

    server = backend_cls.start(program, args.port)
    print(f"SERVING http://127.0.0.1:{server.getPort()}/ program={program.getName()}", flush=True)

    try:
        while True:
            time.sleep(30)
    except KeyboardInterrupt:
        print("stopping", flush=True)
    finally:
        server.stop()
        if program.isChanged():
            program.save("serve_8080 exit", TaskMonitor.DUMMY)
        program.release(consumer)
        project.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
