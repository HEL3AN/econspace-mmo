import unittest

from tools.bench import SCENES
from tools.ci.bench_compare import compare


def rows():
    return [{
        "bench": 1, "scene": scene, "build": "release",
        "resolution": [1920, 1080], "frames": 90, "warmup": 30,
        "gpu": {"renderer": "llvmpipe (LLVM 18.1.8, 256 bits)"},
        "settings": {"treatment": True, "builtLook": 2, "theme": "fleet"},
        "cpuMs": {"total": {"p50": 10}, "present": {"p50": 1}},
    } for scene in SCENES]


class BenchCompareTests(unittest.TestCase):
    def test_matches_scenes_by_name_and_warns_at_twice_the_total(self):
        base, candidate = rows(), rows()
        base[0]["cpuMs"]["total"]["p50"] = 20
        candidate[0]["cpuMs"]["total"]["p50"] = 39.99
        candidate[1]["cpuMs"]["total"]["p50"] = 20
        candidate[2]["cpuMs"]["total"]["p50"] = 25
        candidate[3]["cpuMs"]["present"]["p50"] = 4
        markdown, warnings = compare(base, candidate[::-1])
        self.assertCountEqual(warnings, [SCENES[1], SCENES[2]])
        for scene in SCENES:
            self.assertIn(scene, markdown)

    def test_requires_each_scene_exactly_once(self):
        for bad in (rows()[:-1], rows() + rows()[:1], rows() + [dict(rows()[0], scene="extra")]):
            with self.subTest(scenes=[r["scene"] for r in bad]):
                with self.assertRaises(ValueError):
                    compare(bad, rows())
                with self.assertRaises(ValueError):
                    compare(rows(), bad)

    def test_invalid_frame_times(self):
        for value in (0, float("nan")):
            bad = rows()
            bad[0]["cpuMs"]["total"]["p50"] = value
            with self.subTest(value=value):
                with self.assertRaises(ValueError):
                    compare(bad, rows())
                with self.assertRaises(ValueError):
                    compare(rows(), bad)

    def test_requires_release_on_llvmpipe(self):
        for change in ({"build": "debug"}, {"gpu": {"renderer": "other"}}):
            bad = [dict(row, **change) for row in rows()]
            with self.subTest(change=change), self.assertRaises(ValueError):
                compare(bad, bad)

    def test_settings_must_match(self):
        candidate = rows()
        for row in candidate:
            row["settings"]["treatment"] = False
        with self.assertRaises(ValueError):
            compare(rows(), candidate)
