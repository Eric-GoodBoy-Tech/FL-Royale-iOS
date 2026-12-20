"""Score both views of a captured local 1v1 replay with Everlight."""

from bisect import bisect_right
from contextlib import ExitStack
import zlib
import base64
import copy
import hashlib
import json
import logging
import math
import os
from pathlib import Path
import struct
from typing import NamedTuple

import replay_history
from mobile_fair_app import CapturedNative, MobileFair, _everlight_rendered_actions
from native_runner.arena import cell_to_world, world_to_cell
from native_runner.contracts import ActionKind, ActionV1
from native_runner.battle_env import BattleEnvError, _NativePublicCardPlay
from native_runner.cr_native_env import COMMAND_EXECUTION_DELAY_TICKS, decode_native_card_parameter
from native_runner.rich_telemetry_adapter import RichCombatDeploymentContext


def load_replay(path):
    data = path.read_bytes()
    magic, size, expected = struct.unpack_from("<8sQQ", data)
    payload = data[24:]
    digest = 1469598103934665603
    for byte in payload:
        digest = ((digest ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    if magic != b"REPLAY01" or size != len(payload) or digest != expected:
        raise ValueError("Invalid local replay envelope")
    record = json.loads(payload)
    return json.loads(record["body"]), json.loads(record["summary"]), hashlib.sha256(payload).hexdigest()


class Submission(NamedTuple):
    sequence: int
    owner: int
    tick: int
    due: int
    card: RichCombatDeploymentContext | None
    position: tuple | None
    caster: int | None

    def public_play(self, epoch):
        return _NativePublicCardPlay(self.sequence, epoch, self.due, self.card, self.position)

    def ability(self, view):
        source = 1_000_000_000 + self.caster
        env = view.environment
        raw = env.raw_observation
        ctx = env._rich_context(raw)
        runtime = env._action_player_runtime(self.owner, raw, ctx)
        state, = (a for a in runtime.ability_runtime_states if a.source_entity == source)
        key, = (k for k, cid in ctx.canonical_ids.items() if cid == source)
        return state, source, key

    def register(self, view, frame):
        """Recover an existing queue entry without asking today's policy to select it."""
        env = view.environment
        identity = f"replay:{self.sequence}"
        if self.card is None:
            state, source, key = self.ability(view)
            action = ActionV1(self.owner, ActionKind.ACTIVATE_ABILITY, source_entity=source,
                              ability_id=state.ability_id, action_id=identity)
            env.register_ability(action, state, key, self.tick, self.due)
            return

        d = self.card
        # A previous play may have rotated this hand between two observations.
        for raw in (frame["ordinary"], env.raw_observation):
            player = next(p for p in raw["players"] if p["owner"] == self.owner)
            slot = next((h["handIndex"] for h in player["hand"]
                         if h["cardId"] == d.played_card_global_id
                         and (h["cardParameter"] & 0xffffffff) == d.card_parameter), None)
            if slot is not None:
                break
        if slot is None:
            raise ValueError(f"Missing hand slot for {identity}")
        effective, form = env._policy_effective_identity(
            d.effective_card_global_id, d.form_code,
            form_aliases=env._native_form_aliases(env._rich_context(env.raw_observation)), owner=self.owner)
        grid = world_to_cell(*self.position, clamp=True)
        offset = tuple((coord - center) / 1000 for coord, center in zip(self.position, cell_to_world(grid)))
        action = ActionV1.play(self.owner, slot, grid, card_id=d.played_card_global_id,
                               subcell_offset=offset, action_id=identity)
        runtime = dict(visible_card_id=d.played_card_global_id, effective_card_id=effective,
                       native_effective_card_id=d.effective_card_global_id, effective_cost=d.cost,
                       form_code=form, native_form_code=d.form_code)
        env.register_card(action, runtime, d.card_parameter, d.deck_slot, d.form_name, self.tick, self.due)


def submissions(battle, entries, start=1):
    owners = {}
    for owner in (0, 1):
        avatar = battle[f"avatar{owner}"]
        owners[avatar.get("accountID.hi", 0), avatar.get("accountID.lo", 0)] = owner
    for sequence, entry in enumerate(entries, start):
        if entry["ct"] not in (2, 86):
            continue
        c = entry["c"]
        owner = owners[c.get("idHi", 0), c.get("idLo", 0)]
        if entry["ct"] == 2:
            yield Submission(sequence, owner, c["t"], c["t2"] + 1, None, None, c["cgid"])
            continue
        sel = c["sel"]
        packed = sel["pd"]
        if type(packed) is int and -(1 << 31) <= packed < 0:
            packed += 1 << 32
        d = decode_native_card_parameter(packed)
        card = battle[f"deck{owner}"]["sp"][d.deck_slot]["d"]
        deployment = RichCombatDeploymentContext(sequence, owner, card, sel["os"], d.packed,
                                                 d.deck_slot, d.cost, d.form_code, d.form_name)
        yield Submission(sequence, owner, c["t"], c["t2"] + 1, deployment, (c["px"], c["py"]), None)


class ReplayNative(CapturedNative):
    external_ability_submission = True

    def __init__(self, capture, plays):
        super().__init__(capture)
        self._pending_plays = list(plays)

    def queue_public(self, command):
        if command.card is None:
            return
        play = command.public_play(self.capture["ordinary"]["stateEpoch"])
        # The engine may echo an inherited queue entry after the switch.
        if any((p.tick, p.deployment.owner, p.deployment.card_parameter, p.position) ==
               (play.tick, command.owner, command.card.card_parameter, command.position)
               for p in self._pending_plays):
            return
        self._pending_plays.append(play)
        self._pending_plays.sort(key=lambda p: (p.tick, p.sequence))

    def replay_public_card_plays(self, tick):
        plays = []
        while self._pending_plays and self._pending_plays[0].tick <= tick:
            plays.append(self._pending_plays.pop(0))
        return tuple(plays)


def score_percent(values):
    # Equal estimates give 50% and exchanging the views swaps the percentages.
    difference = (values[0] - values[1]) / 2
    # tanh is the symmetric logistic mapping and remains finite at large values.
    blue = round(50 + 50 * math.tanh(difference))
    return [blue, 100 - blue]


def skill_choice(view, source, cost):
    env = view.environment
    candidates, _ = env._ability_action_candidates(view.actor, env.raw_observation)
    state, (owner, index, secondary) = candidates[source]
    if owner != view.actor:
        raise ValueError("Ability belongs to another actor")
    return [state.attributes["native_action_data_global_id"], -1, index, secondary,
            state.attributes["controller_slot"], cost, -1]


def ranked_actions(view, raw, *, first_only=False):
    """Read the full distribution without feeding hypothetical actions into history."""
    import numpy as np
    from native_runner.training.v4.decoding import ShadowCandidateLegality

    cards = view.batch.candidates
    config = view.tensorizer.config
    stride = 1 + config.board_width * config.board_height
    mass = np.frombuffer(raw, dtype="<f4")
    if not np.isfinite(mass).all() or mass.min() < 0 or abs(float(mass.sum()) - 1) > 1e-4:
        raise ValueError("Invalid first move distribution")
    if first_only:
        best = int(mass.argmax())
        if best == 0:
            return
        ranked = (best,)
    else:
        indices = np.flatnonzero(mass)
        ranked = indices[np.argsort(-mass[indices], kind="stable")[:3]]
    shadow = ShadowCandidateLegality(cards, config, elixir_multiplier=view.observation.time.elixir_multiplier or 1.)
    affordable = shadow.affordable_at_bins().numpy()[0]
    for idx in ranked:
        strength = float(mass[idx])
        if idx == 0:
            yield strength, None, -1, -1
            continue
        row, target = divmod(int(idx) - 1, stride)
        decision = single_action(cards, row, target - 1, affordable)
        action, = view.decode(decision, record=False).actions
        yield strength, action, row, target - 1


def top_moves(view, raw):
    cards = view.batch.candidates
    moves = []
    for strength, action, row, cell in ranked_actions(view, raw):
        if action is None:
            moves.append([strength, 0, -1, 0, 0, 0, 0, -1])
            continue
        cost = round(float(cards.cost[0, row].item()))
        if cell >= 0:
            x, y = view.environment._world_target(action)
            moves.append([strength, action.card_id, action.hand_slot, x, y,
                          int(cards.effective_form[0, row].item()), cost, cell])
        else:
            moves.append([strength, *skill_choice(view, action.source_entity, cost)])
    return moves


def single_action(cards, row, cell, affordable):
    import numpy as np
    delays = np.flatnonzero(affordable[row])
    if not len(delays):
        raise ValueError("Candidate no longer affordable")
    return dict(gate=1, micro_action_count=1, candidate_index=[row, -1],
                candidate_uid=[int(cards.uid[0, row].item()), -1], target_cell=[cell, -1],
                delay_offset_bin=[int(delays[0]), -1])


def selected_action(view, choice):
    from native_runner.training.v4.decoding import ShadowCandidateLegality
    card, slot, x, y, form, cost, cell = choice
    if choice == [0, -1, 0, 0, 0, 0, -1]:
        return None
    cards = view.batch.candidates
    shadow = ShadowCandidateLegality(cards, view.tensorizer.config,
                                      elixir_multiplier=view.observation.time.elixir_multiplier or 1.)
    for row in range(cards.mask.shape[1]):
        if not cards.mask[0, row].item() or round(cards.cost[0, row].item()) != cost:
            continue
        if slot >= 0:
            if (cards.native_hand_slot[0, row].item() != slot or
                    cards.effective_form[0, row].item() != form):
                continue
        elif cards.native_hand_slot[0, row].item() != -1 or cell != -1:
            continue
        decision = single_action(cards, row, cell, shadow.affordable_at_bins().numpy()[0])
        action, = view.decode(decision, record=False).actions
        if slot >= 0 and action.card_id == card and view.environment._world_target(action) == (x, y):
            return decision
        if slot < 0 and skill_choice(view, action.source_entity, cost) == choice:
            return decision
    raise ValueError("Selected action unavailable at takeover")


# A historical portrait has no live hand slot. Positive IDs denote cards
# (native packed parameter), negative IDs denote skill casters (elixir cost).
def skill_portrait(state):
    return [-state.attributes["selected_character_data_global_id"], round(state.elixir_cost or 0)]


def comparison_at(view, incoming, actions):
    actual, suggested = [0, 0], [0, 0]
    command = next((c for c in incoming if c.owner == 0), None)
    if command:
        if command.card:
            actual = [command.card.played_card_global_id, command.card.card_parameter]
        else:
            actual = skill_portrait(command.ability(view)[0])
    if actions:
        action = actions[0]
        env = view.environment
        if action.kind == ActionKind.PLAY_CARD:
            player = next(p for p in env.raw_observation["players"] if p["owner"] == view.actor)
            hand = next(h for h in player["hand"] if h["handIndex"] == action.hand_slot)
            suggested = [hand["cardId"], hand["cardParameter"] & 0xffffffff]
        else:
            states, _ = env._ability_action_candidates(view.actor, env.raw_observation)
            suggested = skill_portrait(states[action.source_entity][0])
    return [actual, suggested]


def valid_portrait(item):
    if not isinstance(item, list) or len(item) != 2 or not all(type(i) is int for i in item):
        return False
    identity, param = item
    if identity == 0:
        return param == 0
    if identity < 0:
        # Native controllers identify a character/building (34/35). Derived
        # hero forms may report the live member's spell instead (26/27/203).
        return -identity // 1000000 in (34, 35, 26, 27, 203) and 0 <= param <= 15
    if identity // 1000000 not in (26, 27, 28, 29):
        return False
    decode_native_card_parameter(param)
    return True


class Evaluation(NamedTuple):
    value: float
    moves: list
    actions: tuple | None  # None only when the comparison could not be decoded.


def display_pair(pair):
    blue, red = pair[0], pair[1]
    return [score_percent((blue.value, red.value))[0], [blue.moves, red.moves]]


SAME_ACTION = object()


class JointEverlight:
    """The first eight outputs retain the live policy ABI. Both heads share state."""

    def __init__(self, run):
        self.run = run

    def __call__(self, inputs):
        return self.run(inputs)


def branch_model(assets, digest):
    import _flort
    path = str(assets / "v4_everlight_fullshape_uint8_embedded.onnx")
    schema = (assets / "production_tensor_schema_everlight_fullshape_uint8.json").read_text()
    binding = (assets / "binding_everlight_fullshape_uint8.json").read_text()
    if (assets / "play_joint.onnx").is_file():
        specs, names = json.loads(schema), json.loads(binding)
        for index, (key, width) in enumerate((("value", 1), ("first_moves", 3463)), 8):
            item = dict(index=index, dtype="float32", shape=[1] if width == 1 else [1, width])
            specs["outputs"].append(dict(item, name=key))
            names["outputs"].append(dict(item, schema_name=key, onnx_name="review_" + key))
        try:
            return JointEverlight(_flort.open_analysis(path, json.dumps(specs), json.dumps(names), digest))
        except RuntimeError as error:
            logging.warning("Everlight 联合图加载失败，改用独立评分和出牌: %s", error)
    return _flort.open_analysis(path, schema, binding, digest)


class EverlightStream:
    """One seat. The view and recurrent input are borrowed for a single decision."""

    def __init__(self, policy):
        self.policy = policy

    def ready(self, view):
        tick = view.environment.raw_observation["tick"]
        return (self.policy is not None and tick >= 90 and
                tick >= view.environment._decision_deadline_native.get(view.actor, 0))

    def actions(self, view, inputs):
        return self.decode(view, self.policy(inputs)) if self.ready(view) else ()

    @staticmethod
    def decode(view, outputs):
        decision = _policy_decision(outputs)
        if not decision:
            return ()
        return _everlight_rendered_actions(view.decode(decision, record=False).actions)

    def close(self):
        self.policy = None  # The backend owns the shared model.


class WaitStream:
    """No additional submissions. A first-move override still takes precedence."""

    def actions(self, view, inputs):
        return ()

    def close(self):
        pass


class ReviewSession:
    """Own the model inputs and recurrent history for each side of one trajectory."""

    def __init__(self, replay, opening, schema, run, commands):
        if opening["source"] != "local-replay" or opening["tick"] != 0:
            raise ValueError("Expected a local replay capture from tick zero")
        self.commands = commands
        self.views = [MobileFair(opening, actor=i, match=replay, everlight=True,
                                 native=ReplayNative(opening, [])) for i in (0, 1)]
        self.schema, self.run = schema, run
        self.states = [[bytes(spec["bytes"]) for spec in schema["inputs"][-3:-1]] for _ in self.views]
        for view in self.views:
            self._read_commands(view, opening, -1)
            if view.environment.submitted:
                view.observation = view.environment.observe(owner=view.actor, policy_features_only=True)
                view.environment.submitted.clear()
            view.batch = view.tensorizer.tensorize(view.observation)

    def _read_commands(self, view, frame, prior):
        env = view.environment
        if self.commands:
            start = bisect_right(self.commands, prior, key=lambda c: c.tick)
            end = bisect_right(self.commands, frame["tick"], key=lambda c: c.tick, lo=start)
            for command in self.commands[start:end]:
                view.native.queue_public(command)
                if command.owner == view.actor:
                    command.register(view, frame)

        actions = []
        for record in env.submitted:
            action = record.action
            if action.kind == ActionKind.PLAY_CARD:
                actions.append((action, record.card_id, record.effective_card_id, record.form_code, None))
            else:
                source = next(e for e in view.observation.entities if e.entity_id == action.source_entity)
                actions.append((action, record.source_card_id, record.source_card_id,
                                view.tensorizer._runtime_form(source), source.position))
        view.last_actions = actions
        view.tensorizer.record_submissions(actions)

    def observe(self, frame, *, owner=None, boundary=False):
        for view in self.views if owner is None else (self.views[owner],):
            self._read_commands(view, frame, view.environment.raw_observation["tick"])
            view.observe(frame, boundary=boundary)
            view.environment.discard_settled()

    def restore(self, frame, record):
        replay_history.restore(self.views, frame, record)
        tick = frame["tick"]
        for view in self.views:
            view.native._pending_plays.clear()
        for command in self.commands:
            if command.tick > tick:
                break
            if tick < command.due:
                for view in self.views:
                    view.native.queue_public(command)

    def fork(self, *, blue_only=False):
        # Episode trackers are mutable. The shared production catalogs are immutable.
        from dataclasses import fields
        from native_runner.training.v4.factory import production_semantic_bundle
        bundle = production_semantic_bundle()
        catalogs = [getattr(bundle, field.name) for field in fields(bundle)]
        child = copy.copy(self)
        child.states = list(self.states)
        views = [copy.copy(view) for view in (self.views[:1] if blue_only else self.views)]
        for view in views:
            env = view.environment
            catalogs.extend((env.card_specs, env.ability_specs, env.effect_catalog))
            catalogs.extend(view.native._pending_plays)
            view.batch = None  # The next observation builds a new batch.
        child.views = copy.deepcopy(views, {id(obj): obj for obj in catalogs})
        return child

    def evaluate(self, owner, *, candidates=False, first_only=False, policy=None, choice=None, stream=None):
        """Consume the current observation once. Both models see the same prior state."""
        view = self.views[owner]
        tick = view.environment.raw_observation["tick"]
        inputs = view.ordered_inputs(self.schema) + self.states[owner] + [bytes([tick == 0])]
        joint = None
        if (choice is None and not first_only and type(stream) is EverlightStream
                and isinstance(stream.policy, JointEverlight) and stream.ready(view)):
            joint = stream.policy(inputs)
            hidden, cell, raw, distribution = joint[6:]
        else:
            raw, hidden, cell, distribution = self.run(inputs)
        value, = struct.unpack("<f", raw)
        if not math.isfinite(value):
            raise ValueError(f"Non-finite replay estimate for owner {owner}")
        self.states[owner] = [hidden, cell]
        if first_only:
            # Reuse the tray decoder without converting to UI fields and back.
            try:
                first = next(ranked_actions(view, distribution, first_only=True), None)
            except (BattleEnvError, ValueError) as error:
                logging.warning("复盘一选解码失败 tick=%s: %s", tick, error)
                return Evaluation(value, [], None)
            return Evaluation(value, [], (first[1],) if first else ())
        moves = top_moves(view, distribution) if candidates else []
        if choice is not None:
            decision = selected_action(view, choice)
            actions = _everlight_rendered_actions(view.decode(decision, record=False).actions) if decision else ()
        elif joint is not None:
            actions = stream.decode(view, joint)
        elif stream is not None:
            actions = stream.actions(view, inputs)
        elif policy is not None:
            actions = EverlightStream(policy).actions(view, inputs)
        else:
            actions = ()
        return Evaluation(value, moves, actions)

    def alternative(self, frame, actions, incoming):
        """Price a single replacement at T on the next real observation U."""
        tick = self.views[0].environment.raw_observation["tick"]
        if any(c.due <= frame["tick"] for c in incoming if c.owner == 0):
            return None
        if not actions and not any(c.owner == 0 for c in incoming):
            return SAME_ACTION
        child = self.fork(blue_only=True)
        child.commands = tuple(c for c in incoming if c.owner != 0)
        if actions:
            view = child.views[0]
            view.native.simulated_command_delay_ticks = COMMAND_EXECUTION_DELAY_TICKS
            actions = _everlight_rendered_actions(actions)
            submit = view.environment.submit_actions({0: actions}, actor=0)
            request = next(submit, None)
            if request is None:
                return None
            _, slot, _, _, _, delay = request
            receipt = dict(ok=True, queuedTick=tick, executeTick=tick + delay)
            if tick + delay <= frame["tick"]:
                return None
            if slot >= 0:
                hand = next(h for h in view.environment.raw_observation["players"][0]["hand"]
                            if h["handIndex"] == slot)
                info = decode_native_card_parameter(hand["cardParameter"])
                receipt.update(hand, formCode=info.form_code, formName=info.form_name)
            try:
                submit.send(receipt)
            except StopIteration:
                pass
            else:
                raise ValueError("Expected a single first move")
        child.observe(frame, owner=0)
        return child.evaluate(0).value

    def score(self):
        return score_percent([self.evaluate(side).value for side in (0, 1)])

    def checkpoint(self):
        raw = b"".join(blob for side in self.states for blob in side)
        return base64.b64encode(raw).decode("ascii")

    def restore_checkpoint(self, encoded):
        sizes = [item["bytes"] for item in self.schema["inputs"][-3:-1]]
        blobs = struct.unpack("".join(f"{size}s" for size in sizes * 2), base64.b64decode(encoded))
        self.states = [list(blobs[:2]), list(blobs[2:])]


# Checkpoints contain state immediately before the next observation.
INTERVAL = 60


def review_model(assets):
    import _flort
    assets = Path(assets)
    binding_text = (assets / "binding_everlight_replay_value.json").read_text()
    binding = json.loads(binding_text)
    schema = json.loads((assets / "production_tensor_schema_everlight_fullshape_uint8.json").read_text())
    schema["outputs"] = [dict(item, name=item["schema_name"]) for item in binding["outputs"]]
    session = _flort.open_analysis(str(assets / "v4_everlight_replay_value.onnx"),
                                   json.dumps(schema), binding_text, binding["sha256"])
    return schema, session, binding


def _policy_decision(raw):
    names = ("gate", "micro_action_count", "candidate_index", "candidate_uid",
             "target_cell", "delay_offset_bin")
    return {name: struct.unpack("<q", blob)[0] if index < 2 else list(struct.unpack("<qq", blob))
            for index, (name, blob) in enumerate(zip(names, raw[:6], strict=True))}


def review(digest, model_digest, points):
    return {"replay_payload_sha256": digest, "model_sha256": model_digest,
            "abilities": ReplayNative.external_ability_submission, "submitted_actions": True, "points": points}


def cached_history(path, digest, binding, schema):
    try:
        payload = path.read_bytes()
    except FileNotFoundError:
        return {}
    except OSError as exc:
        logging.warning("复盘缓存读取失败 %s: %s", path.name, exc)
        return {}

    sizes = [item["bytes"] for item in schema["inputs"][-3:-1]]
    state_size = sum(sizes) * 2
    try:
        data = json.loads(payload)
        if (data["replay_payload_sha256"] != digest or data["model_sha256"] != binding["sha256"]
                or data.get("submitted_actions") is not True
                or data["abilities"] is not ReplayNative.external_ability_submission):
            raise ValueError("analysis inputs differ")
        rows = data["points"]
        end = rows[-1]["tick"]
        if type(end) is not int or not 0 < end <= 100000 or "winner" not in rows[-1]:
            raise ValueError("missing terminal sample")
        result = {}
        for tick, point in zip((*range(0, end, 5), end), rows, strict=True):
            if 0 < tick < end:
                delta = point["prior_delta"]
                if delta is not None and (type(delta) not in (float, int) or not math.isfinite(delta)):
                    raise ValueError("invalid first move delta")
                if delta is not None and delta > 0:
                    pair = point["comparison"]
                    if not isinstance(pair, list) or len(pair) != 2 or not all(map(valid_portrait, pair)):
                        raise ValueError("invalid replay comparison")
            blue, red = point["percent"]
            if (type(point["tick"]) is not int or tick != point["tick"] or
                    type(blue) is not int or type(red) is not int or
                    not 0 <= blue <= 100 or blue + red != 100):
                raise ValueError("invalid sample")
            if tick < end and (tick + 5) % INTERVAL == 0 and "state" in point:
                if len(base64.b64decode(point["state"], validate=True)) != state_size:
                    raise ValueError("invalid checkpoint")
            if "environment" in point and tick and tick % INTERVAL == 0:
                state = result[tick - 5].get("state")
                if state is not None:
                    replay_history.validate(tick, point["environment"], state)
                else:
                    point.pop("environment")
            result[tick] = point
        return result
    except (KeyError, TypeError, ValueError, IndexError, RecursionError) as exc:
        logging.warning("复盘缓存受损，删除后重建 %s: %s", path.name, exc)
        try:
            path.unlink(missing_ok=True)
        except OSError as error:
            logging.warning("复盘缓存删除失败 %s: %s", path.name, error)
        return {}


class FeatureCache:
    """Main-line analysis only. Native snapshots stay with the engine."""

    def __init__(self, path, digest, binding, schema):
        self.target = Path(path).with_suffix(".review.json")
        self.digest, self.model = digest, binding["sha256"]
        self.rows = cached_history(self.target, digest, binding, schema)

    def display(self):
        return [[t, p["percent"][0], p.get("prior_delta"), p.get("comparison")]
                for t, p in self.rows.items()]

    @staticmethod
    def interval(rows):
        # A printable curve can lack the paired before/after state needed
        # to resume. Let the existing sequential path repair missing windows.
        if not rows:
            return 0
        for tick in range(INTERVAL, max(rows), INTERVAL):
            if "environment" not in rows[tick] or "state" not in rows[tick - 5]:
                return 0
        return INTERVAL

    def publish(self, points):
        temp = self.target.with_suffix(".tmp")
        try:
            temp.write_text(json.dumps(review(self.digest, self.model, points),
                                       separators=(",", ":"), allow_nan=False))
            os.replace(temp, self.target)
        except OSError:
            temp.unlink(missing_ok=True)


class Analysis:
    """Single ordered writer. Checkpoints are before the indexed sample."""
    def __init__(self, replay, summary, schema, run, cached=None):
        self.replay, self.summary = replay, summary
        self.commands = tuple(sorted(submissions(replay["battle"], replay["cmd"]), key=lambda c: c.tick))
        self.schema, self.run = schema, run
        self.cached = cached or {}
        self.needs_write = not self.cached
        self.points, self.frames, self.history = [], {}, {}
        self.end = self.cursor = self.first = None
        self.epoch = None
        self.next_tick = 0

    def append(self, frame):
        tick, raw = frame["tick"], frame["ordinary"]
        if tick != 0 and not self.next_tick:
            raise ValueError("Missing opening frame")
        if self.end is not None or frame["source"] != "local-replay" or tick != raw["tick"]:
            raise ValueError("Invalid observation")
        if tick == 0 and not self.next_tick:
            self.epoch = raw["stateEpoch"]
            self.main = ReviewSession(self.replay, frame, self.schema, self.run, self.commands)
        if raw["stateEpoch"] != self.epoch:
            raise ValueError("Replay epoch changed")
        if raw["finalized"]:
            crowns = [self.summary[f"player{i}"]["stars"] for i in (0, 1)]
            if raw["crownsRaw"] != crowns or not self.next_tick - 5 < tick <= self.next_tick:
                raise ValueError("Invalid terminal")
            self.end = tick
            winner = raw["winner"]
            percent = [50, 50] if winner is None else ([100, 0] if winner == 0 else [0, 100])
            point = dict(tick=tick, winner=winner, percent=percent)
            self.main = self.first = None
        else:
            if tick != self.next_tick:
                raise ValueError("Unexpected replay cadence")
            self.frames[tick] = zlib.compress(json.dumps(frame, separators=(",", ":")).encode(), 1)
            save = tick and tick % INTERVAL == 0 and "environment" not in self.cached.get(tick, {})
            if save:
                prior = [replay_history.before_observation(v) for v in self.main.views]
            alternative = comparison = None
            if tick:
                if not self.cached and self.first is not None:
                    try:
                        start = bisect_right(self.commands, tick - 5, key=lambda c: c.tick)
                        end = bisect_right(self.commands, tick, key=lambda c: c.tick, lo=start)
                        incoming = self.commands[start:end]
                        alternative = self.main.alternative(frame, self.first, incoming)
                        if alternative is not None and alternative is not SAME_ACTION:
                            comparison = comparison_at(self.main.views[0], incoming, self.first)
                    except (BattleEnvError, ValueError, StopIteration) as error:
                        # A failed portrait lookup cannot produce a complete comparison.
                        alternative = None
                        logging.warning("复盘一选无法比较 tick=%s: %s", tick - 5, error)
                self.main.observe(frame)
            # A complete curve is useful even when a checkpoint is missing.
            # Advance both models only in intervals that need a new checkpoint.
            boundary = tick - tick % INTERVAL + INTERVAL
            point = self.cached.get(tick)
            checkpoint = self.cached.get(boundary - 5)
            if point is None:
                blue = self.main.evaluate(0, first_only=True)
                self.first = blue.actions
                percent = score_percent((blue.value, self.main.evaluate(1).value))
                point = dict(tick=tick, percent=percent)
                if tick:
                    point["prior_delta"] = (0.0 if alternative is SAME_ACTION else
                                            None if alternative is None else alternative - blue.value)
                    if point["prior_delta"] is not None and point["prior_delta"] > 0:
                        point["comparison"] = comparison
            elif checkpoint is not None and "winner" not in checkpoint and "state" not in checkpoint:
                self.main.score()
            if save:
                point["environment"] = replay_history.encode(tick, self.main.views, prior, self.points[-1]["state"])
                self.needs_write = True
            self.next_tick += 5
            if self.next_tick == boundary:
                if "state" in point:
                    self.main.restore_checkpoint(point["state"])
                else:
                    self.needs_write = True
                    point["state"] = self.main.checkpoint()
                self.history[self.next_tick] = self.main.fork()
        self.points.append(point)
        return point

    def seek_interval(self):
        return FeatureCache.interval(self.cached)

    def sample(self, frame):
        tick = frame["tick"]
        if tick != frame["ordinary"]["tick"] or tick not in self.cached or frame["ordinary"]["finalized"]:
            raise ValueError("Invalid replay window")
        if tick == 0:
            self.frames.clear()
            self.cursor = None
        self.frames[tick] = zlib.compress(json.dumps(frame, separators=(",", ":")).encode(), 1)
        return [tick]

    def at(self, tick, live=None):
        # Leave the target transition for the caller, including exact checkpoints.
        anchor = tick - tick % INTERVAL
        # A focus cursor owns the state after the last shown sample. Transfer
        # it only when the incoming observation is strictly newer, up to 5 ticks.
        if self.cursor and self.cursor[0] - 5 < tick <= self.cursor[0]:
            session = self.cursor[1]
            self.cursor = None
            anchor = tick
        else:
            session = self.history[anchor].fork() if anchor in self.history else None
        for t in (*range(anchor, tick, 5), tick):
            frame = live if t == tick and live else json.loads(zlib.decompress(self.frames[t]))
            if t == 0:
                session = ReviewSession(self.replay, frame, self.schema, self.run, self.commands)
            elif session is None:
                opening = json.loads(zlib.decompress(self.frames[0]))
                session = ReviewSession(self.replay, opening, self.schema, self.run, self.commands)
                session.restore_checkpoint(self.cached[t - 5]["state"])
                session.restore(frame, self.cached[t]["environment"])
            else:
                if t == tick and live:
                    replay_history.attach_live(session.views, frame)
                session.observe(frame, boundary=t == tick)
            if t != tick:
                session.score()
        return session

    def candidates(self, tick):
        session = self.at(tick)
        pair = [session.evaluate(side, candidates=True) for side in (0, 1)]
        self.cursor = tick + 5, session
        return display_pair(pair)


def score_points(replay, summary, stream, schema, run):
    analysis = Analysis(replay, summary, schema, run)
    for line in stream:
        frame = json.loads(line)
        if frame["schema"] == "local-replay-capture-end.v1":
            if analysis.end and frame["complete"] and frame["lastTick"] == analysis.end and not stream.read(1):
                return
            break
        yield analysis.append(frame)
    raise ValueError("Incomplete replay capture")


class ReplayBranch:
    def __init__(self, analysis, frame, policy=None, *, providers=None):
        self.tick = frame["tick"]
        if frame["ordinary"]["tick"] != self.tick or frame["ordinary"]["finalized"]:
            raise ValueError("Takeover needs a live observation")
        self.session = analysis.at(self.tick, frame)
        self.battle = analysis.replay["battle"]
        self.pending = {}
        self.partial = {}
        # The native queue retains submissions through T. Both private pending
        # records and scheduled public events already belong to this fork.
        self.sequence = [len(analysis.replay["cmd"])] * 2
        self.session.commands = ()
        for view in self.session.views:
            view.native.simulated_command_delay_ticks = COMMAND_EXECUTION_DELAY_TICKS

        # Prepare both seats before publishing the branch. Factories create
        # fresh progress on every takeover, including repeated visits to T.
        if providers is None:
            providers = (lambda owner, tick: EverlightStream(policy),) * 2
        blue, red = providers
        self.streams = []
        with ExitStack() as resources:
            for owner, create in enumerate((blue, red)):
                stream = create(owner, self.tick)
                resources.callback(stream.close)
                self.streams.append(stream)
            self.resources = resources.pop_all()

    def close(self):
        try:
            for submission in self.pending.values():
                submission.close()
        finally:
            self.pending.clear()
            self.partial.clear()
            self.resources.close()

    def advance(self, owner, frame, plays):
        view = self.session.views[owner]
        if owner in self.pending or frame["tick"] != view.environment.raw_observation["tick"] + 5:
            raise ValueError("Branch cadence changed")
        for command in submissions(self.battle, plays, self.sequence[owner] + 1):
            view.native.queue_public(command)
        self.sequence[owner] += len(plays)
        self.session.observe(frame, owner=owner)
        return self.decide(frame["tick"], (owner,))

    def resume(self, receipts):
        commands = []
        for owner, receipt in receipts:
            submission = self.pending.pop(owner)
            if receipt is not None and not receipt["ok"]:
                # The world moved while thinking. Discard the rejected action
                # and its dependent suffix, without inventing an execution.
                submission.close()
                continue
            try:
                commands.append(submission.send(receipt))
                self.pending[owner] = submission
            except StopIteration:
                pass
        return commands

    def decide(self, tick, owners, *, choice=None):
        # Only the displayed estimates need to meet at the same tick.
        pair = self.partial.setdefault(tick, {})
        for owner in owners:
            result = self.session.evaluate(owner, candidates=True, stream=self.streams[owner],
                                           choice=choice if owner == 0 else None)
            pair[owner] = result
            env = self.session.views[owner].environment
            self.pending[owner] = env.submit_actions({owner: result.actions}, actor=owner)
        commands = self.resume((owner, None) for owner in owners)
        if len(pair) < 2:
            return [None, [], commands]
        del self.partial[tick]
        return [*display_pair(pair), commands]


class ReviewBackend:
    """All operations on one serial worker. Native owns both battle clocks."""
    def __init__(self, path, assets, digest, policy_sha, *, providers=None):
        self.providers = providers
        replay, summary, actual = load_replay(Path(path))
        if actual != digest:
            raise ValueError("Replay changed before analysis")
        self.assets, self.policy_sha = Path(assets), policy_sha
        self.policy = self.branch = None
        schema, run, binding = review_model(assets)
        self.cache = FeatureCache(path, digest, binding, schema)
        self.analysis = Analysis(replay, summary, schema, run, self.cache.rows)

    def close(self):
        branch, self.branch = self.branch, None
        if branch is not None:
            branch.close()

    def call(self, op, payload):
        return json.dumps(self.dispatch(op, json.loads(payload)), allow_nan=False)

    def dispatch(self, op, data):
        a = self.analysis
        if op == "index":
            return [self.dispatch("cache", None), a.seek_interval()]
        if op == "window":
            a.frames = {0: a.frames[0]}
            a.cursor = None
            return a.sample(data)
        if op == "sample":
            return a.sample(data)
        if op == "cache":
            return self.cache.display()
        if op == "append":
            point = a.append(data)
            if a.end and a.needs_write:
                self.cache.publish(a.points)
            return [point["tick"], point["percent"][0], bool(a.end), point.get("prior_delta"), point.get("comparison")]
        if op == "focus":
            return a.candidates(data)
        if op in ("prepare_policy", "start"):
            if self.providers is None and self.policy is None:
                self.policy = branch_model(self.assets, self.policy_sha)
            if op == "prepare_policy":
                return []
            frame, choice = data
            branch = ReplayBranch(a, frame, self.policy, providers=self.providers)
            try:
                reply = branch.decide(branch.tick, (0, 1), choice=choice)
            except Exception:
                branch.close()
                raise
            if self.branch is not None:
                self.branch.close()
            self.branch = branch
            return reply
        if op == "advance":
            return self.branch.advance(*data)
        if op == "receipts":
            return self.branch.resume(data)
        if op == "exit":
            self.close()
            return []
        raise ValueError(op)
