#!/usr/bin/env python3
"""Take the scenes that `make_key_art.py` composes, from the Release build.

    python tools/promo/capture_scenes.py --build build-release --out scenes [--only O G1 G2 ST]
    python tools/promo/capture_scenes.py --build build-release --out scenes --only COMET --comet-wait

It starts one server on 127.0.0.1 with a fixed seed (a world is its seed, so the same planets are
there every time), walks a pilot to each subject with the client's `--warp`, and saves one frame
through the screen treatment with the HUD off (`--shot`, so the window stays hidden). The server
and every client are stopped before the script ends.

What the subjects are (seed 7, three centres; system r17-1-1, "Rhoordor", a yellow star):
    O   the oceanic planet and its moon          G1  the gas giant, near, with moons and a belt
    G2  the same gas giant, further off          ST  the trade hub, "Rhoordor Exchange"
    COMET  a comet's tails; the console's `event comet` has a 30 minute omen, so this waits.

A planet's place is f(world time): angle + speed / radius * t, from the system's document. The
script reads the documents from `econserver galaxydump`, and counts t from the server's start.
Frames are 1920x1080 at the client's own scale; the planets fill about 1000 px of it.
"""
import argparse
import datetime
import json
import math
import os
import subprocess
import sys
import time

SEED, CENTRES, SYSTEM, PORT = "7", "3", "r17-1-1", "50811"

# name: (kind, index or position, zoom).  A planet's zoom is in client units: the disc is
# about 2 * zoom * (planet size) pixels across.
SCENES = {
    "O": ("planet", 1, "0.026"),
    "G1": ("planet", 3, "0.019"),
    "G2": ("planet", 3, "0.012"),
    "ST": ("pos", (516500.0, 213800.0), "0.42"),
}


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build-release")
    ap.add_argument("--out", required=True)
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--comet-wait", action="store_true",
                    help="start a comet, wait out its omen, and take it")
    args = ap.parse_args()
    repo = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
    bin_ = os.path.abspath(os.path.join(repo, args.build, "bin"))
    exe = ".exe" if os.name == "nt" else ""
    server, client = os.path.join(bin_, "server", "econserver" + exe), os.path.join(bin_, "game", "econspace" + exe)
    env = dict(os.environ, ECONSPACE_DATA=os.path.join(repo, "data"))
    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)
    world = os.path.join(out, "_world")

    gal = json.loads(run([server, "galaxydump", SEED, "--centres", CENTRES], env=env).stdout)
    docs = {}
    for region in gal["regions"].values():
        docs.update(region.get("documents", {}))
    planets = docs[SYSTEM]["planets"]

    srv = subprocess.Popen([server, "host", PORT, "--seed", SEED, "--centres", CENTRES, "--world", world],
                           env=env, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, text=True)
    t0 = time.time()
    try:
        time.sleep(6)
        comet_at = None
        if args.comet_wait:
            srv.stdin.write("event comet %s\n" % SYSTEM)
            srv.stdin.flush()
            comet_at = time.time() + 31 * 60
        wanted = args.only or list(SCENES)
        for i, name in enumerate(n for n in wanted if n in SCENES):
            kind, where, zoom = SCENES[name]
            t = time.time() - t0 + 12  # the warp takes about this long
            if kind == "planet":
                p = planets[where]
                R = p["orbitRadius"]
                a = p["angle"] + p["orbitSpeed"] / R * t
                x, y = math.cos(a) * R, math.sin(a) * R
            else:
                x, y = where
            cmd = [client, "connect", "127.0.0.1", PORT, "promo%d" % i, "pw", "--start", SYSTEM,
                   "--treated", "--nohud", "--size", "1920", "1080", "--zoom", zoom,
                   "--warp", str(x), str(y), "--shot", os.path.join(out, name + ".png"),
                   "--frames", "900"]
            run(cmd, env=env, timeout=120)
            print("took", name)
        if args.comet_wait:
            print("the comet arrives in about", int(max(0, comet_at - time.time()) / 60), "min; waiting")
            time.sleep(max(0, comet_at - time.time()))
            print("the comet is up: look for it with the overview (HUD on) and take it by hand with"
                  " --warp at its position; its tails point away from the star")
    finally:
        srv.terminate()
        try:
            srv.wait(timeout=20)
        except subprocess.TimeoutExpired:
            srv.kill()


if __name__ == "__main__":
    sys.exit(main())
