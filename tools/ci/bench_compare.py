"""Compare two llvmpipe runs made on the same runner, using the client's frame clock (#363)."""
import json
import math
import os
import sys

from tools.bench import SCENES


def index(rows):
    scenes = {}
    for row in rows:
        scene = row["scene"]
        if scene in scenes or scene not in SCENES:
            raise ValueError(f"duplicate or unknown scene: {scene}")
        if (row["bench"] != 1 or row["build"] != "release"
                or row["resolution"] != [1920, 1080] or row["frames"] != 90
                or row["warmup"] != 30 or "llvmpipe" not in row["gpu"]["renderer"].lower()):
            raise ValueError(f"{scene}: expected a 1080p Release run on llvmpipe, 30 + 90 frames")
        total = row["cpuMs"]["total"]["p50"]
        present = row["cpuMs"]["present"]["p50"]
        if not (math.isfinite(total) and total > 0 and math.isfinite(present) and present >= 0):
            raise ValueError(f"{scene}: invalid frame times")
        scenes[scene] = row
    if len(scenes) != len(SCENES):
        raise ValueError("missing scenes: " + ", ".join(sorted(set(SCENES) - scenes.keys())))
    return scenes


def compare(base, candidate):
    before, after = index(base), index(candidate)
    lines = ["### Software rendering at 1920 x 1080",
             "Median milliseconds on llvmpipe. Frame time includes present.", "",
             "| Scene | Base | Candidate | Ratio | Base present | Candidate present |",
             "| --- | ---: | ---: | ---: | ---: | ---: |"]
    warnings = []
    for scene in SCENES:
        a, b = before[scene], after[scene]
        if a["gpu"] != b["gpu"] or a["settings"] != b["settings"]:
            raise ValueError(f"{scene}: different renderers or settings")
        old, new = a["cpuMs"], b["cpuMs"]
        x, y = old["total"]["p50"], new["total"]["p50"]
        if y >= 2 * x:
            warnings.append(scene)
        lines.append(f"| {scene} | {x:.2f} | {y:.2f} | {y / x:.2f}x | "
                     f"{old['present']['p50']:.2f} | {new['present']['p50']:.2f} |")
    return "\n".join(lines), warnings


def read(path):
    with open(path, encoding="utf-8") as source:
        return [json.loads(line) for line in source]


if __name__ == "__main__":
    report, slow = compare(read(sys.argv[1]), read(sys.argv[2]))
    print(report)
    if "GITHUB_STEP_SUMMARY" in os.environ:
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
            print(report, file=summary)
    for name in slow:
        print(f"::warning::{name} took at least twice as long on llvmpipe. Recheck on hardware.")
