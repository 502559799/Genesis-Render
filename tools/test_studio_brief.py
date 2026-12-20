import unittest

import studio_brief as brief


def spec(*checks):
    return dict(goal="保护基地", loop="移动与防御", controls="E", outcome="生存", visuals="俯视",
                assumptions=[], requirements=[dict(source=1, acceptance="护盾", check=c) for c in checks])


class BriefTests(unittest.TestCase):
    def test_parts_keep_numbers_and_long_tail(self):
        parts = brief.request_parts("按 E 开启 1.5 秒护盾，冷却 3 秒。\nNo timer. Keep 1,000 points!")
        self.assertEqual([p["text"] for p in parts],
                         ["按 E 开启 1.5 秒护盾，", "冷却 3 秒。", "No timer.", "Keep 1,000 points!"])
        long = brief.request_parts("\n".join(map(str, range(25))))
        self.assertEqual(len(long), 16)
        self.assertTrue(long[-1]["text"].endswith("\n24"))

    def test_reject_uncovered_invalid_and_conflicting_checks(self):
        parts = brief.request_parts("激活护盾")
        with self.assertRaisesRegex(ValueError, "Missing acceptance"):
            brief.validate(spec(None), brief.request_parts("激活护盾。禁用武器。"))
        for checks in (
            [dict(field="hero.hp", op="changed")],
            [dict(field="hero", op="custom")],
            [dict(field="hero", op="becomes", value=[])],
            [dict(field="hp", op="becomes", value=float("nan"))],
            [dict(field="hp", op="increase"), dict(field="hp", op="decrease")],
            [dict(field="hp", op="becomes", value=x) for x in (True, 1)],
        ):
            with self.subTest(checks=checks), self.assertRaises(ValueError):
                brief.validate(spec(*checks), parts)

    def test_a_moving_clock_cannot_stand_in_for_the_feature(self):
        data = spec(dict(field="shield", op="becomes", value=True), None)
        for before, after in [(False, 1), (False, False), (True, True), (None, True)]:
            with self.assertRaisesRegex(ValueError, "R1 failed"):
                brief.evaluate(data, {"time": 0, "shield": before}, {"time": 1, "shield": after})
        self.assertEqual(brief.evaluate(data, {"shield": False}, {"shield": True}), ["R1"])

    def test_typed_comparisons_do_not_disclose_snapshot_values(self):
        data = spec(dict(field="ammo", op="decrease"), dict(field="hits", op="increase"),
                    dict(field="phase", op="changed"), dict(field="hits", op="becomes", value=2))
        before = dict(ammo=3, hits=0, phase="title")
        after = dict(ammo=2, hits=2., phase="running")
        self.assertEqual(brief.evaluate(data, before, after), ["R1", "R2", "R3", "R4"])
        with self.assertRaisesRegex(ValueError, "R1 failed") as err:
            brief.evaluate(data, before, dict(after, ammo="private data"))
        self.assertNotIn("private data", str(err.exception))


if __name__ == "__main__":
    unittest.main()
