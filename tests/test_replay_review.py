"""Exercise replay scoring with constructed local match data and no device."""
import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import numpy  # Load native extensions before patch.dict restores sys.modules.

RUNTIME = Path(__file__).resolve().parents[1] / "src/runtime"
sys.path.insert(0, str(RUNTIME / "python"))

from chef_fixtures import _ordinary, _rich, build_card_catalog
from replay_review import ReviewBackend, score_percent


def skill_frame():
    o = _ordinary()
    r = _rich(o)
    p = o["players"][0]
    q = r["players"][0]
    q.update(ownerRootValidated=True, abilityRuntime=[])
    for i, (card, name) in enumerate(
        [(26000072, "ArcherQueenRapid"), (26000074, "GoldenKnightChain")]
    ):
        cost = int(build_card_catalog().by_id[card].elixir_cost)
        p["deck"][i]["cardId"] = card
        p["hand"][i].update(
            cardId=card,
            commandCardId=card,
            cost=cost,
            cardParameter=(cost << 28) | ((i + 1) << 22),
        )
        for f in (o, r):
            entry = f["objects"][6 + i]
            entry.update(cardId=card, owner=0)
        key = [0, -2, 5000006 + i]
        r["objects"][6 + i]["entityKey"] = key
        q["abilityRuntime"].append(
            dict(
                controllerSlot=i + 1,
                actionDataGlobalId=88000001 + i,
                actionDataName=name,
                selectedCharacterDataGlobalId=(34000092, 34000091)[i],
                remainingCooldownMs=0,
                configuredCooldownMs=0,
                remainingChargesRaw=1,
                maxCharges=1,
                buttonState=2,
                buttonStateLabel="Ready",
                available=True,
                championEntityKeys=[key],
            )
        )
    return dict(ordinary=o, rich=r)


class ReplayReviewTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.path = self.root / "battle-test.bin"
        self.output = self.path.with_suffix(".review.json")
        battle = {}
        for owner, player in enumerate(_ordinary()["players"]):
            battle[f"avatar{owner}"] = {"accountID.lo": owner + 1}
            battle[f"deck{owner}"] = {"sp": [{"d": x["cardId"]} for x in player["deck"]],
                                      "sc": [{"d": 159000000}]}
        payload = json.dumps({
            "body": json.dumps({"battle": battle, "cmd": []}),
            "summary": json.dumps({"player0": {"stars": 1}, "player1": {"stars": 0}}),
        }).encode()
        self.digest = hashlib.sha256(payload).hexdigest()
        checksum = 1469598103934665603
        for byte in payload:
            checksum = ((checksum ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
        self.path.write_bytes(struct.pack("<8sQQ", b"REPLAY01", len(payload), checksum) + payload)
        schema = "production_tensor_schema_everlight_fullshape_uint8.json"
        (self.root / schema).write_bytes((RUNTIME / "abi" / schema).read_bytes())
        (self.root / "binding_everlight_replay_value.json").write_text(
            json.dumps({"sha256": "a" * 64, "outputs": []}))

        (self.root / "binding_everlight_fullshape_uint8.json").write_text("{}")
        self.calls = []

        def run(inputs):
            previous = inputs[-3][0]
            self.calls.append(previous)
            state = bytes([previous + 1]) * 3072
            return bytes(4), state, state, struct.pack("<f", 1.) + bytes(3462 * 4)

        module = SimpleNamespace(open_analysis=lambda *args: run)
        self.enterContext(patch.dict(sys.modules, {"_flort": module}))
        self.enterContext(patch("replay_review.INTERVAL", 10))

    def frame(self, tick, end=False):
        ordinary = _ordinary()
        ordinary.update(tick=tick, finalized=end, ended=end, winner=0,
                        crownsRaw=[1, 0] if end else [0, 0])
        return dict(schema="test", source="local-replay", tick=tick,
                    ordinary=ordinary, rich=_rich(ordinary))

    def open(self):
        return ReviewBackend(self.path, self.root, self.digest, "a"*64)

    def test_packed_everlight_inputs_match_padded_reference(self):
        from mobile_fair_app import MobileFair
        from replay_review import ReplayNative

        frame = skill_frame()
        view = MobileFair(frame, actor=0, everlight=True, native=ReplayNative(frame, []))
        view.batch = view.tensorizer.tensorize(view.observation)
        schema = json.loads((self.root / "production_tensor_schema_everlight_fullshape_uint8.json").read_bytes())
        expected, empty = [], []
        for i, spec in enumerate(schema["inputs"][:89]):
            source = view.batch
            for name in spec["name"].split("."):
                source = getattr(source, name)
            source = source.detach().cpu().numpy()
            if not source.size:
                empty.append(i)
            dtype = {"float32": "<f4", "int64": "<i8", "uint8": "u1"}[spec["dtype"]]
            target = numpy.full(spec["shape"], -1 if spec["name"] == "active_effects.parent_index" else 0,
                                dtype=dtype)
            target[tuple(slice(0, n) for n in source.shape)] = source
            expected.append(target.tobytes(order="C"))
        actual = view.ordered_inputs(schema)
        self.assertEqual(actual, expected)
        self.assertTrue(empty)
        again = view.ordered_inputs(schema)
        for i in empty:
            self.assertIs(actual[i], again[i])

    def test_in_flight_play_across_seek_takeover_and_exit(self):
        from replay_review import submissions

        def play(tick, slot):
            hand = self.frame(0)["ordinary"]["players"][0]["hand"][slot]
            return dict(ct=86, c=dict(idLo=1, t=tick, t2=tick+20, px=5500, py=6500,
                                     sel=dict(pd=hand["cardParameter"], os=hand["cardId"])))

        entries = [play(8, 0), play(13, 1)]
        backend = self.open()
        a = backend.analysis
        a.commands = tuple(submissions(a.replay["battle"], entries))
        for t in (0, 5, 10, 15, 19):
            backend.dispatch("append", self.frame(t, t == 19))

        def check(session, count):
            actor, peer = session.views
            self.assertEqual(len(actor.environment._pending), 1)
            reasons = actor.observation.action_mask.reasons
            self.assertEqual(reasons["slots"]["0"], "pending_execution")
            self.assertEqual(reasons["reserved_elixir"], 3)
            self.assertEqual(len(actor.last_actions), count)
            self.assertEqual(len(peer.last_actions), 0)
            self.assertFalse(peer.environment._pending)
            for view in session.views:
                self.assertEqual([p.tick for p in view.native._pending_plays], [29])

        check(a.at(10), 1)
        self.assertEqual(len(a.at(15).views[0].environment._pending), 2)
        reopened = self.open()
        reopened.analysis.commands = a.commands
        reopened.dispatch("sample", self.frame(0))
        reopened.dispatch("window", self.frame(10))
        for source, t in ((reopened, 10), (backend, 8), (reopened, 10)):
            source.dispatch("start", [self.frame(t), None])
            branch = source.branch
            check(branch.session, 1)
            for side in (0, 1):
                branch.advance(side, self.frame(t+5), entries[:1])
            check(branch.session, 0)
            source.dispatch("exit", [])
        self.assertFalse(a.at(7, self.frame(7)).views[0].environment._pending)

    def test_only_accepted_prefix_enters_next_observation(self):
        from native_runner.contracts import ActionV1
        from replay_review import ReplayBranch
        backend = self.open()
        frame = self.frame(0)
        backend.dispatch("append", frame)
        branch = ReplayBranch(backend.analysis, frame, None)
        view = branch.session.views[0]
        pair = tuple(ActionV1.play(0, slot, (8, 8), execute_offset_ticks=1, next_decision_ticks=5)
                     for slot in (0, 1))
        branch.pending[0] = view.environment.submit_actions({0: pair}, actor=0)
        self.assertEqual(branch.resume([(0, None)])[0][1], 0)
        receipt = dict(frame["ordinary"]["players"][0]["hand"][0], ok=True, executeTick=21,
                       queuedTick=0, formCode=0, formName="Basic")
        self.assertEqual(branch.resume([(0, receipt)])[0][1], 1)
        self.assertEqual(branch.resume([(0, {"ok": False})]), [])
        branch.advance(0, self.frame(5), [])
        self.assertEqual([entry[0].hand_slot for entry in view.last_actions], [0])
        self.assertEqual(view.tensorizer._previous_action.micro_action_count.item(), 1)
        self.assertEqual(view.observation.action_mask.reasons["reserved_elixir"], 3)

    def test_skill_sources_and_external_receipts(self):
        from mobile_fair_app import MobileFair
        from replay_review import ReplayNative, top_moves, selected_action, comparison_at

        def observe(frame):
            view = MobileFair(frame, actor=0, everlight=True, native=ReplayNative(frame, []))
            view.batch = view.tensorizer.tensorize(view.observation)
            return view

        view = observe(skill_frame())
        self.assertEqual(len(view.observation.action_mask.ability_sources), 2)
        mass = numpy.zeros(3463, dtype="<f4")
        mass[[1 + 4*577, 1 + 5*577]] = [.6, .4]
        first, second = top_moves(view, mass.tobytes())
        for slot, move in enumerate((first, second), 1):
            # Each selection starts an independent takeover from the same tick.
            view = observe(skill_frame())
            self.assertEqual(move[5], slot)
            actions = view.decode(selected_action(view, move[1:])).actions
            pair = comparison_at(view, (), actions)
            self.assertEqual(pair, [[0, 0], [-[34000092, 34000091][slot-1], move[6]]])
            submit = view.environment.submit_actions({0: actions}, actor=0)
            self.assertEqual(next(submit), (0, -1, 0, -2, 5000005 + slot, 1))
            with self.assertRaises(StopIteration):
                submit.send({"ok": True, "executeTick": 21, "queuedTick": 20})
            self.assertEqual(view.environment._pending_abilities[0].controller_slot, slot)

        frame = skill_frame()
        frame["rich"]["players"][0]["abilityRuntime"][0].update(
            buttonState=10, buttonStateLabel="ChampionCasting", available=False, remainingChargesRaw=0)
        view = observe(frame)
        self.assertEqual(len(view.observation.action_mask.ability_sources), 1)
        with self.assertRaisesRegex(ValueError, "unavailable"):
            selected_action(view, first[1:])
        self.assertIsNotNone(selected_action(view, second[1:]))

    def test_analysis_and_policy_share_one_history_transition(self):
        backend = self.open()
        for tick in range(0, 95, 5):
            backend.dispatch("append", self.frame(tick))
        session = backend.analysis.at(90)
        prior = session.states[0][0][0]

        def policy(inputs):
            self.assertIs(inputs, analyze.call_args.args[0])
            self.assertEqual(inputs[-3][0], prior)
            return [bytes(8)] * 2 + [struct.pack("<qq", -1, -1)] * 4

        with patch.object(session, "run", wraps=session.run) as analyze:
            decide = Mock(side_effect=policy)
            session.evaluate(1, candidates=True, policy=decide)
            decide.assert_called_once()
            self.assertEqual(session.states[1][0][0], prior + 1)
            self.assertEqual(session.states[0][0][0], prior)
            wait = [0, -1, 0, 0, 0, 0, -1]
            session.evaluate(0, candidates=True, policy=decide, choice=wait)
            decide.assert_called_once()
            self.assertEqual(session.states[0][0][0], prior + 1)
            self.assertEqual(analyze.call_count, 2)

    def test_joint_heads_share_one_transition_only_when_policy_is_due(self):
        from replay_review import EverlightStream, JointEverlight
        backend = self.open()
        for tick in range(0, 95, 5):
            backend.dispatch("append", self.frame(tick))
        session = backend.analysis.at(90)
        before = session.states[0]
        score_only = Mock(wraps=session.run)
        session.run = score_only
        dist = struct.pack("<f", 1.) + bytes(3462 * 4)
        joint = Mock(return_value=[bytes(8)] * 2 + [struct.pack("<qq", -1, -1)] * 4 +
                     [b'h' * 3072, b'c' * 3072, struct.pack("<f", .25), dist])
        stream = EverlightStream(JointEverlight(joint))
        with patch.object(session.views[0], "decode", return_value=SimpleNamespace(actions=())):
            result = session.evaluate(0, candidates=True, stream=stream)
        self.assertEqual(result.value, .25)
        self.assertEqual(joint.call_args.args[0][-3:-1], before)
        self.assertEqual(session.states[0], [b'h' * 3072, b'c' * 3072])
        score_only.assert_not_called()
        # A forced opening and a blocked decision use the score-only path.
        session.evaluate(1, stream=stream, choice=[0, -1, 0, 0, 0, 0, -1])
        other = backend.analysis.at(90)
        other.views[0].environment._decision_deadline_native[0] = 95
        other.run = score_only
        self.assertEqual(other.evaluate(0, stream=stream).actions, ())
        self.assertEqual(score_only.call_count, 2)
        joint.assert_called_once()

    def test_joint_load_failure_keeps_the_separate_policy_path(self):
        from replay_review import branch_model
        (self.root / "play_joint.onnx").touch()
        (self.root / "binding_everlight_fullshape_uint8.json").write_text('{"outputs": []}')
        with patch("_flort.open_analysis", side_effect=[RuntimeError("missing head"), "legacy"]) as load:
            with self.assertLogs(level="WARNING"):
                self.assertEqual(branch_model(self.root, "a"*64), "legacy")
        self.assertEqual(len(json.loads(load.call_args_list[0].args[1])["outputs"]), 10)
        self.assertEqual(len(json.loads(load.call_args_list[1].args[1])["outputs"]), 8)

    def test_exact_takeover_and_cadence(self):
        backend = self.open()
        for t in (0, 5, 10, 15):
            backend.dispatch("append", self.frame(t))
        wait = [0, -1, 0, 0, 0, 0, -1]
        for tick in (0, 1, 2, 3, 4, 10, 11, 12, 13, 14, 15):
            self.calls.clear()
            result = backend.call("start", json.dumps([self.frame(tick), wait]))
            self.assertEqual(json.loads(result), [50, [[[1., *wait]]] * 2, []])
            self.assertEqual(self.calls[-2:], [(tick + 4)//5] * 2)
            for view in backend.branch.session.views:
                self.assertEqual(view.environment.raw_observation["tick"], tick)
            with self.assertRaisesRegex(ValueError, "cadence"):
                backend.dispatch("advance", [0, self.frame(tick+1), []])
            self.assertEqual(backend.dispatch("advance", [1, self.frame(tick + 5), []]), [None, [], []])
            self.assertEqual(backend.dispatch("advance", [0, self.frame(tick + 5), []]), json.loads(result))
            backend.dispatch("exit", [])
            self.assertIsNone(backend.branch)

    def test_prepare_policy_and_transfer_only_preceding_focus(self):
        backend = self.open()
        with patch("_flort.open_analysis", wraps=sys.modules["_flort"].open_analysis) as load:
            for _ in range(2):
                backend.dispatch("prepare_policy", None)
            self.assertIsNone(backend.branch)
            self.assertFalse(self.calls)
            for t in (0, 5, 10):
                backend.dispatch("append", self.frame(t))
            for t in (5, 6, 7, 8, 9, 10, 0):
                backend.dispatch("focus", 5)
                backend.dispatch("start", [self.frame(t), None])
                for view in backend.branch.session.views:
                    self.assertEqual(view.environment.raw_observation["tick"], t)
                self.assertEqual(self.calls[-2:], [(t + 4)//5] * 2)
                backend.dispatch("exit", [])
            load.assert_called_once()

    def test_repeated_takeover_and_cached_history(self):
        for reuse in (False, True):
            backend = self.open()
            self.assertEqual(bool(backend.dispatch("cache", None)), reuse)
            self.calls.clear()
            for t in (0, 5, 10, 13):
                backend.dispatch("append", self.frame(t, t == 13))
            self.assertEqual(self.calls, [] if reuse else [0, 0, 1, 1, 2, 2])
            self.assertEqual(backend.analysis.history[10].states[0][0][0], 2)
            for _ in range(2):
                self.calls.clear()
                backend.dispatch("focus", 10)
                backend.dispatch("start", [self.frame(12), None])
                self.assertEqual(self.calls, [2, 2, 3, 3])
        self.assertNotIn("moves", self.output.read_text())

    def test_reopen_seek_and_takeover_without_prefix(self):
        original = self.open()
        for t in (0, 5, 10, 15, 20, 25, 29):
            original.dispatch("append", self.frame(t, t == 29))
        reopened = self.open()
        self.assertEqual(reopened.dispatch("index", None)[1], 10)
        reopened.dispatch("sample", self.frame(0))
        for anchor in (20, 10, 20):
            reopened.dispatch("window", self.frame(anchor))
            self.assertEqual(set(reopened.analysis.frames), {0, anchor})
            for t in (anchor, anchor + 5):
                if t != anchor:
                    reopened.dispatch("sample", self.frame(t))
                self.assertEqual(reopened.dispatch("focus", t), original.dispatch("focus", t))
                for target in (t, t + 2):
                    self.calls.clear()
                    reopened.dispatch("start", [self.frame(target), None])
                    self.assertEqual(self.calls[-2:], [(target + 4) // 5] * 2)
                    reopened.dispatch("exit", [])
        self.assertFalse(reopened.analysis.history)
        self.assertFalse(reopened.analysis.points)

    def test_new_viewing_and_live_ring_have_independent_sequences(self):
        original = self.open()
        for tick in (0, 5, 10, 15, 19):
            original.dispatch("append", self.frame(tick, tick == 19))

        def capture(tick, sequence):
            ordinary = self.frame(tick)["ordinary"]
            ordinary.update(generation=17, stateEpoch=24)
            rich = _rich(ordinary)
            rich["combatEvents"].update(epochFirstSequence=sequence, oldestRetainedSequence=sequence,
                                        nextSequence=sequence)
            return dict(source="local-replay", tick=tick, ordinary=ordinary, rich=rich)

        reopened = self.open()
        reopened.dispatch("sample", capture(0, 20))
        reopened.dispatch("window", capture(10, 987))
        reopened.dispatch("focus", 10)
        reopened.dispatch("start", [capture(12, 42), None])
        for view in reopened.branch.session.views:
            self.assertEqual(view.environment._combat_event_identity, (17, 24))
            self.assertEqual(view.environment._combat_next_sequence, 42)

    def test_environment_repair_and_damage(self):
        def populate(b):
            for t in (0, 5, 10, 13):
                b.dispatch("append", self.frame(t, t == 13))
        populate(self.open())
        data = json.loads(self.output.read_text())
        data["points"][2].pop("environment")
        self.output.write_text(json.dumps(data))
        b = self.open()
        self.assertEqual(b.dispatch("index", None)[1], 0)
        self.calls.clear()
        populate(b)
        self.assertFalse(self.calls)
        self.assertEqual(self.open().analysis.seek_interval(), 10)
        data = json.loads(self.output.read_text())
        data["points"][2]["environment"]["body"] = "broken"
        self.output.write_text(json.dumps(data))
        with self.assertLogs(level="WARNING"):
            self.assertFalse(self.open().analysis.cached)
        self.assertTrue(self.path.exists())
        self.assertFalse(self.output.exists())

    def test_delta_follows_previous_sample_and_requires_complete_cache(self):
        backend = self.open()
        with patch("replay_review.ReviewSession.alternative", side_effect=[.125, -.25]):
            replies = [backend.dispatch("append", self.frame(t, t == 13))
                       for t in (0, 5, 10, 13)]
        self.assertEqual([row[3] for row in replies], [None, .125, -.25, None])
        self.calls.clear()
        rows, interval = self.open().dispatch("index", None)
        self.assertEqual(interval, 10)
        self.assertEqual(rows, [[t, blue, delta, pair] for t, blue, _, delta, pair in replies])
        self.assertEqual(self.calls, [])
        data = json.loads(self.output.read_text())
        del data["points"][1]["prior_delta"]
        self.output.write_text(json.dumps(data))
        with self.assertLogs(level="WARNING"):
            reopened = self.open()
        self.assertEqual(reopened.dispatch("index", None), [[], 0])
        self.assertTrue(self.path.exists())
        self.assertFalse(self.output.exists())

    def test_champion_skill_comparison_survives_reopen(self):
        from replay_review import skill_portrait
        knight = SimpleNamespace(attributes={"selected_character_data_global_id": 34000091},
                                 elixir_cost=1)
        pair = [skill_portrait(knight), [0, 0]]
        backend = self.open()
        with patch("replay_review.ReviewSession.alternative", return_value=.1), \
             patch("replay_review.comparison_at", return_value=pair):
            for tick in (0, 5, 10, 13):
                backend.dispatch("append", self.frame(tick, tick == 13))
        self.calls.clear()
        for _ in range(2):
            rows, interval = self.open().dispatch("index", None)
            self.assertEqual(interval, 10)
            self.assertEqual(rows[1][-1], pair)
        self.assertFalse(self.calls)

    def test_comparison_caches_first_submitted_card_and_rejects_missing_pair(self):
        from replay_review import submissions
        b = self.open()
        hand = self.frame(0)["ordinary"]["players"][0]["hand"]
        commands = [dict(ct=86, c=dict(idLo=1, t=i+1, t2=i+21, px=5500, py=6500,
                                        sel=dict(pd=h["cardParameter"], os=h["cardId"])))
                    for i, h in enumerate(hand[:2])]
        b.analysis.commands = tuple(submissions(b.analysis.replay["battle"], commands))
        with patch("replay_review.ReviewSession.alternative", return_value=.1):
            for tick in (0, 5, 8):
                b.dispatch("append", self.frame(tick, tick == 8))
        expected = [[hand[0]["cardId"], hand[0]["cardParameter"]], [0, 0]]
        self.assertEqual(self.open().dispatch("cache", None)[1][-1], expected)
        data = json.loads(self.output.read_text())
        del data["points"][1]["comparison"]
        self.output.write_text(json.dumps(data))
        with self.assertLogs(level="WARNING"):
            self.assertEqual(self.open().dispatch("cache", None), [])
        self.assertTrue(self.path.exists())

    def test_cache_repairs_only_missing_interval(self):
        def populate(backend):
            for tick in (0, 5, 10, 15, 20, 23):
                backend.dispatch("append", self.frame(tick, tick == 23))

        populate(self.open())
        data = json.loads(self.output.read_text())
        self.assertNotIn("schema", data)
        self.assertNotIn("version", data)
        expected = data["points"][3].pop("state")
        data["future_field"] = True
        self.output.write_text(json.dumps(data))
        backend = self.open()
        self.assertEqual(len(backend.dispatch("cache", None)), 6)
        self.calls.clear()
        populate(backend)
        self.assertEqual(self.calls, [2, 2, 3, 3])
        self.assertEqual(json.loads(self.output.read_text())["points"][3]["state"], expected)
        self.calls.clear()
        populate(self.open())
        self.assertEqual(self.calls, [])

    def test_reject_changed_choice_and_incomplete_cache(self):
        backend = self.open()
        backend.dispatch("append", self.frame(0))
        with self.assertRaises(ValueError):
            backend.dispatch("start", [self.frame(0), [123, 0, 1, 1, 0, 0, 0]])
        self.assertFalse(self.output.exists())
        backend.dispatch("append", self.frame(5))
        backend.dispatch("append", self.frame(8, True))
        result = json.loads(self.output.read_text())
        self.assertEqual(result["replay_payload_sha256"], self.digest)
        self.assertEqual([row["percent"] for row in result["points"]], [[50, 50], [50, 50], [100, 0]])
        result["points"].pop()
        self.output.write_text(json.dumps(result))
        with self.assertLogs(level="WARNING") as logs:
            rebuilt = self.open()
        self.assertIn("缓存受损", logs.output[0])
        self.assertEqual(rebuilt.dispatch("cache", None), [])
        self.assertFalse(self.output.exists())
        for tick in (0, 5, 8):
            rebuilt.dispatch("append", self.frame(tick, tick == 8))
        self.assertEqual(len(self.open().dispatch("cache", None)), 3)
        self.assertTrue(self.path.exists())

    def test_both_submissions_wait_for_receipts_and_exit_discards_pending(self):
        backend = self.open()
        backend.dispatch("append", self.frame(0))
        seen = []

        def submit(env, actions, *, actor):
            receipt = yield (actor, 0, 42, 500, 500, 21)
            seen.append((actor, receipt["executeTick"]))

        with patch("native_runner.battle_env.BattleEnvV1.submit_actions", submit):
            for cancel in (True, False):
                _, _, commands = backend.dispatch("start", [self.frame(0), None])
                self.assertEqual([command[0] for command in commands], [0, 1])
                with self.assertRaisesRegex(ValueError, "cadence"):
                    backend.dispatch("advance", [0, self.frame(5), []])
                if not cancel:
                    self.assertEqual(backend.dispatch("receipts", [
                        [0, {"ok": True, "executeTick": 21}], [1, {"ok": True, "executeTick": 22}]]), [])
                backend.dispatch("exit", [])
                self.assertIsNone(backend.branch)
        self.assertEqual(seen, [(0, 21), (1, 22)])

    def test_actor_receipts_do_not_gate_peer_or_mix_display_ticks(self):
        backend = self.open()
        backend.dispatch("append", self.frame(0))
        backend.dispatch("start", [self.frame(0), None])
        seen = []

        def submit(env, actions, *, actor):
            tick = env.raw_observation["tick"]
            if actor == 0:
                receipt = yield (actor, 0, 42, 500, 500, 1)
                seen.append((tick, receipt["executeTick"]))

        def advance(side, tick):
            return backend.dispatch("advance", [side, self.frame(tick), []])

        with patch("native_runner.battle_env.BattleEnvV1.submit_actions", submit):
            self.assertIsNone(advance(0, 5)[0])
            self.assertEqual(advance(1, 5)[0], 50)
            self.assertIsNone(advance(1, 10)[0])
            with self.assertRaisesRegex(ValueError, "cadence"):
                advance(0, 10)
            backend.dispatch("receipts", [[0, {"ok": False}]])
            self.assertEqual(advance(0, 10)[0], 50)
            backend.dispatch("receipts", [[0, {"ok": True, "executeTick": 14}]])
            self.assertEqual(seen, [(10, 14)])
            self.assertFalse(backend.branch.partial)
            self.assertFalse(backend.branch.pending)

    def test_providers_are_per_takeover_and_first_wait_is_an_override(self):
        from replay_review import WaitStream
        seen = []
        class Source(WaitStream):
            def __init__(self, seat, tick):
                self.seat = seat
                seen.append(("open", seat, tick))

            def actions(self, view, inputs):
                seen.append(("poll", self.seat, view.environment.raw_observation["tick"]))
                return ()

            def close(self):
                seen.append(("close", self.seat))

        backend = ReviewBackend(self.path, self.root, self.digest, "a"*64,
                                providers=(Source, Source))
        backend.dispatch("append", self.frame(0))
        wait = [0, -1, 0, 0, 0, 0, -1]
        for _ in range(2):
            seen.clear()
            backend.dispatch("start", [self.frame(0), wait])
            self.assertEqual(seen, [("open", 0, 0), ("open", 1, 0), ("poll", 1, 0)])
            backend.dispatch("advance", [0, self.frame(5), []])
            self.assertEqual(seen[-1], ("poll", 0, 5))
            backend.close()
            backend.close()
            self.assertEqual(seen[-2:], [("close", 1), ("close", 0)])
        self.assertIsNone(backend.policy)

        def fail(*args):
            raise ValueError("unavailable seat")
        backend.providers = (Source, fail)
        with self.assertRaisesRegex(ValueError, "unavailable seat"):
            backend.dispatch("start", [self.frame(0), None])
        self.assertEqual(seen[-2:], [("open", 0, 0), ("close", 0)])
        self.assertIsNone(backend.branch)

    def test_identity_and_symmetry(self):
        with self.assertRaisesRegex(ValueError, "changed"):
            ReviewBackend(self.path, self.root, "0"*64, "a"*64)
        self.assertEqual(score_percent([1, 1]), [50, 50])
        self.assertEqual(score_percent([1, -1]), score_percent([-1, 1])[::-1])
