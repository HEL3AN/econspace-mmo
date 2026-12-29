#!/usr/bin/env python3
"""Runs the client's bench scenes against a throwaway local server and prints a table (#363).

    python tools/bench.py ./build-release/bin                 # every scene, 1920x1080
    python tools/bench.py ./build-release/bin --scenes battle,hud --frames 600
    python tools/bench.py ./build-release/bin --notreat --builtlook 0 --json out.jsonl

The bench is only meaningful in a Release build: an unoptimised one is two to five times
slower and points at the wrong costs. The server is started on a free port, on a world in a
temporary folder, private, and stopped at the end. Standard library only.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

SCENES = ["station", "station_far", "gate", "battle", "crowd", "hud"]


def exe(name):
    return name + (".exe" if os.name == "nt" else "")


def start_server(bin_dir, world, data):
    server = os.path.join(bin_dir, "server", exe("econserver"))
    subprocess.run([server, "init", world, "--private", "--port", "0", "--data", data],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    log_path = world + ".log"
    log = open(log_path, "w")
    proc = subprocess.Popen([server, "host", "0", "--world", world, "--open", "--data", data],
                            stdout=log, stderr=subprocess.STDOUT)
    for _ in range(300):
        time.sleep(0.2)
        with open(log_path) as f:
            m = re.search(r"EconSpace server on port (\d+)", f.read())
        if m:
            return proc, int(m.group(1))
        if proc.poll() is not None:
            break
    proc.kill()
    sys.exit("the server did not start; see " + log_path)


def run_scene(bin_dir, port, scene, args, account):
    client = os.path.join(bin_dir, "game", exe("econspace"))
    cmd = [client, "connect", "127.0.0.1", str(port), account, "benchbench",
           "--start", "random", "--data", args.data, "--bench", scene, "--frames", str(args.frames),
           "--warmup", str(args.warmup)]
    if args.size:
        cmd += ["--size", str(args.size[0]), str(args.size[1])]
    if args.notreat:
        cmd += ["--notreat"]
    if args.builtlook is not None:
        cmd += ["--builtlook", str(args.builtlook)]
    if args.theme:
        cmd += ["--theme", args.theme]
    out = subprocess.run(cmd, capture_output=True, text=True, timeout=args.timeout)
    lines = [json.loads(l) for l in out.stdout.splitlines() if l.startswith('{"bench"')]
    if out.returncode or not lines:
        sys.stderr.write(out.stderr[-2000:])
        sys.exit("scene %s failed (exit %d, %d results)" % (scene, out.returncode, len(lines)))
    for row in lines:
        if args.theme and row["settings"]["theme"] != args.theme:
            sys.exit("scene %s used theme %s, expected %s"
                     % (scene, row["settings"]["theme"], args.theme))
    return lines


def table(results):
    first = results[0]
    g = first["gpu"]
    print("GPU: %s (%s), %s" % (g["renderer"], g["vendor"], g["version"]))
    print("%s build, %dx%d, built look %s, treatment %s, theme %s, %d frames per scene"
          % (first["build"], first["resolution"][0], first["resolution"][1],
             first["settings"]["builtLookName"],
             "on" if first["settings"]["treatment"] else "off",
             first["settings"]["theme"], first["frames"]))
    print()
    cols = ["world", "built3d", "treatment", "hud", "present"]
    head = "%-12s" % "scene" + "".join("%11s" % c for c in cols) + "%9s%9s%9s%9s" % (
        "cpu work", "gpu work", "total", "p99")
    print(head + "    (median ms; phases cpu/gpu; work = all but the swap)")
    for r in results:
        cpu, gpu = r["cpuMs"], r["gpuMs"]
        row = "%-12s" % r["scene"]
        for c in cols:
            g_ = ("%.1f" % gpu[c]["p50"]) if c in gpu else "-"
            row += "%11s" % ("%.1f/%s" % (cpu[c]["p50"], g_))
        row += "%9.2f%9.2f%9.2f%9.2f" % (cpu["work"]["p50"], gpu["work"]["p50"],
                                         cpu["total"]["p50"], cpu["total"]["p99"])
        print(row)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("bin", help="the build's bin folder, e.g. ./build-release/bin")
    ap.add_argument("--scenes", default=",".join(SCENES))
    ap.add_argument("--frames", type=int, default=300)
    ap.add_argument("--warmup", type=int, default=120)
    ap.add_argument("--size", type=int, nargs=2, metavar=("W", "H"))
    ap.add_argument("--notreat", action="store_true")
    ap.add_argument("--builtlook", type=int)
    ap.add_argument("--theme")
    ap.add_argument("--json", help="also append each result line to this file")
    ap.add_argument("--data", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                   "..", "data"),
                    help="the game's data folder (default: the repository's)")
    ap.add_argument("--work", help="where the throwaway world goes (default: the system's "
                                   "temporary folder)")
    ap.add_argument("--timeout", type=int, default=300)
    args = ap.parse_args()

    work = tempfile.mkdtemp(prefix="econbench-", dir=args.work)
    world = os.path.join(work, "world")
    proc, port = start_server(args.bin, world, args.data)
    results = []
    try:
        for i, scene in enumerate(args.scenes.split(",")):
            results += run_scene(args.bin, port, scene, args, "bench%d" % i)
    finally:
        proc.terminate()
        try:
            proc.wait(10)
        except subprocess.TimeoutExpired:
            proc.kill()
        shutil.rmtree(work, ignore_errors=True)
    if args.json:
        with open(args.json, "a") as f:
            for r in results:
                f.write(json.dumps(r) + "\n")
    table(results)


if __name__ == "__main__":
    main()
