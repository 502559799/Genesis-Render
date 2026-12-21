"""Scene-first draft gates, authored widgets, protected layouts and prefab dependencies."""

import copy
import json
from pathlib import Path
import tempfile
import unittest

import genesis_cli
import studio_agent as agent
import studio_revision as rev
import studio_ui as ui
import test_studio_resume as fixture


PREFAB = "prefabs/add.prefab.json"
PLAN = dict(widgets={"add": "button"}, probe="add", prefabs=[PREFAB])
BUTTON = dict(name="Add", components=dict(ui_layout=dict(offset=[90, 50]), ui_widget=dict(id="add", kind="button")))
INSTANCE = dict(name="Counter", prefab=dict(source=PREFAB, overrides={"": dict(ui_widget=dict(id="plus"))}))
TEMPLATE = dict(prefab_version=1, entities=[BUTTON])


class SceneUITest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        fixture.init_project(self.root)
        self.scene = dict(entities=[BUTTON, INSTANCE, dict(name="Actor")])
        (self.root / rev.SCENE).write_text(rev.dump(self.scene))
        (self.root / "prefabs").mkdir()
        (self.root / PREFAB).write_text(rev.dump(TEMPLATE))

    def test_contract(self):
        self.assertEqual(ui.contract(PLAN), PLAN)
        for change in (dict(widgets={"add": "Button"}), dict(probe="none"), dict(widgets={"add": "panel"}),
                       dict(prefabs=[PREFAB, PREFAB]), dict(prefabs=["prefabs/../x.prefab.json"]),
                       dict(widgets={"a b": "label"}), dict(controls={})):
            with self.subTest(change=change), self.assertRaises(ValueError):
                ui.contract(dict(PLAN, **change))

    def test_prefab_allowlist_and_connected_tree(self):
        other = dict(BUTTON, name="Other")
        ui.check_prefab(dict(TEMPLATE, entities=[BUTTON, dict(other, parent="Add")]))
        for doc in (None, {}, dict(TEMPLATE, entities=[]), dict(TEMPLATE, entities=[BUTTON, other]),
                    dict(TEMPLATE, entities=[dict(BUTTON, parent="Unknown")]),
                    dict(TEMPLATE, entities=[dict(BUTTON, components=dict(ui_layout={}, script={}))])):
            with self.subTest(doc=doc), self.assertRaises(ValueError):
                ui.check_prefab(doc)
        edits = dict(edits=[dict(path=PREFAB, content=rev.dump(TEMPLATE))])
        for opts in ({}, dict(ui=PLAN, preserve=rev.snapshot(self.root))):
            with self.assertRaisesRegex(ValueError, "protected"):
                agent.update_files(self.root, edits, **opts)
        agent.update_files(self.root, edits, ui=PLAN)

    def test_incremental_layout_and_lua_protection(self):
        base = rev.snapshot(self.root)
        def apply(edit):
            agent.update_files(self.root, dict(edits=[edit]), preserve=base)
        for nodes in ([INSTANCE, BUTTON], [BUTTON], [BUTTON, INSTANCE, dict(BUTTON, name="Shadow")],
                      [dict(BUTTON, parent="Actor"), INSTANCE], [BUTTON, dict(INSTANCE, prefab=dict(source=PREFAB))]):
            with self.assertRaises(ValueError):
                apply(dict(path=rev.SCENE, content=rev.dump(dict(entities=nodes))))
        for script in ("world:find('Add').UILayout.size=vec2(2,3)",
                       "local l = world:find('Add'):get('UILayout')\nl.offset = vec2(0,0)"):
            with self.assertRaisesRegex(ValueError, "UILayout"):
                apply(dict(path=rev.MAIN, content=script))
        self.assertEqual(rev.snapshot(self.root), base)
        apply(dict(path=rev.SCENE, append_entities=[dict(name="Actor2")]))
        apply(dict(path=rev.MAIN, content="-- e.UILayout.size = vec2(1,1)\ngenesis.ui_visible('Add',true)"))
        self.assertEqual(ui.authored(json.loads((self.root / rev.SCENE).read_text())), ui.authored(self.scene))
        legacy = "local r = world:find('Root'):get('UILayout')\nr.offset = vec2(1,2)\n"
        ui.protect_script(legacy, legacy + "r.visible=false")

    def test_only_reachable_ui_and_modules(self):
        (self.root / rev.SCENE).write_text(rev.dump(dict(entities=[
            INSTANCE, dict(name="Main", components=dict(script=dict(path=rev.MAIN)))])))
        (self.root / rev.MAIN).write_text("require('lib.stars')")
        linked = agent.gameplay_sources(self.root, linked_only=True)
        self.assertIn(PREFAB, linked)
        self.assertIn("scripts/lib/stars.lua", linked)
        linked[rev.MAIN] += "\n-- game_ui:button('x')\ngame_ui:joystick('move',1,2,3)"
        ui.check_sources(PLAN, linked)
        linked["scripts/lib/stars.lua"] = "local g=game_ui\ng:label('score',1,2)"
        with self.assertRaisesRegex(ValueError, "immediate"):
            ui.check_sources(PLAN, linked)
        del linked[PREFAB]
        with self.assertRaisesRegex(ValueError, "prefab"):
            ui.check_sources(PLAN, linked)

    def test_runtime_requires_authored_ids_and_visible_real_probe(self):
        node = dict(id="add", entity_id=5, kind="button", layout=True, explicit_id=True)
        visible = dict(node, w=40, h=20)
        opening = dict(scene_ui=[node])
        self.assertEqual(ui.check_runtime(PLAN, [opening, dict(ui_widgets=[visible])]), ["add"])
        for controls in ([], [node, node], [dict(node, explicit_id=False)], [dict(node, layout=False)],
                         [dict(node, kind="label")]):
            with self.assertRaises(ValueError):
                ui.check_runtime(PLAN, [dict(scene_ui=controls, ui_widgets=[visible])])
        for widgets in ([], [dict(visible, w=2)], [dict(visible, entity_id=7)],
                        [visible, dict(kind="label")], [dict(kind="button", id="add")]):
            with self.assertRaises(ValueError):
                ui.check_runtime(PLAN, [dict(opening, ui_widgets=widgets)])
        with self.assertRaisesRegex(ValueError, "not visible"):
            ui.check_runtime(dict(PLAN, widgets={"add": "label"}), [
                dict(scene_ui=[dict(node, kind="label")], ui_widgets=[dict(visible, kind="label", label=" ")])])

    def test_prefab_cycle_vs_shared_template_and_missing_override(self):
        (self.root / rev.MANIFEST).write_text(rev.dump(dict(name="Game", entry_scene=rev.SCENE)))
        instance = copy.deepcopy(INSTANCE)
        scene = dict(entities=[instance, dict(INSTANCE, name="Other")])
        (self.root / rev.SCENE).write_text(rev.dump(scene))
        self.assertEqual(genesis_cli.validate_project(self.root)["errors"], [])
        instance["prefab"]["overrides"][""] = dict(components=dict(ui_widget=dict(texture="textures/missing.png")))
        (self.root / rev.SCENE).write_text(rev.dump(scene))
        (self.root / PREFAB).write_text(rev.dump(dict(TEMPLATE, entities=[INSTANCE])))
        errors = str(genesis_cli.validate_project(self.root)["errors"])
        self.assertIn("missing.png", errors)
        self.assertIn("PREFAB_CYCLE", errors)

    def test_review_approval_binds_policy_and_blocks_unauthorized_migration(self):
        f = fixture.StudioResumeTest()
        f.setUp()
        self.addCleanup(f.doCleanups)
        def tool(name, args):
            reply = f.tool(name, args)
            if name == "genesis_get_api_schema":
                reply["schema"]["types"] = {"UILayout": {}, "UIWidget": {}}
            return reply
        f.server.call_tool.side_effect = tool
        plan = dict(fixture.PLAN, brief=fixture.BRIEF, assets=[], scene_ui=PLAN)
        reviewed = f.worker(dict(plan, reuse_modules=["pads"]), plan, review_design=True, ui_policy="components")
        self.assertIn("add (button)", reviewed["design_review"])
        self.assertEqual([m["stage"] for m in f.models], ["Game design", "Design repair"])
        self.assertNotIn("pads", json.loads(f.models[0]["user"])["reusable_modules"])
        self.assertEqual(f.worker(resume=True, accept_design=True)["kind"], "error")
        self.assertTrue(f.worker(fixture.DISCONNECT, resume=True, accept_design=True,
                                 ui_policy="components")["resumable"])
        self.assertEqual(json.loads(f.models[0]["user"])["scene_ui"], PLAN)
        self.assertNotIn("game_ui:label(text", f.models[0]["system"])
        self.assertFalse(f.root.exists())

    def test_preserve_existing_game_rejects_replan_and_keeps_old_lua(self):
        f = fixture.StudioResumeTest()
        f.setUp()
        self.addCleanup(f.doCleanups)
        fixture.init_project(f.root)
        (f.root / rev.SCENE).write_text(rev.dump(dict(entities=[BUTTON])))
        plan = dict(fixture.PLAN, brief=fixture.BRIEF, assets=[], replan=True)
        result = f.worker(plan, new=False, review_design=True, ui_policy="preserve")
        self.assertEqual(result["kind"], "error")
        self.assertIn("Edit or migrate UI", str(result))
        self.assertEqual((f.root / rev.MAIN).read_text(), "score = 0\n")
