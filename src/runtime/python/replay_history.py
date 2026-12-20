"""Durable fair-view history at the native replay snapshot boundary."""
import base64
from collections import deque
from dataclasses import fields
from enum import Enum
import hashlib
import json
import zlib

from native_runner.battle_env import _CombatEvolutionEntity, _PendingRecord, _PendingAbilityRecord
from native_runner.contracts import (
    ActionV1, ActionKind, TargetKind, CausalGroupKind, CausalGroupRefV1,
    CombatEventKind, CombatEventV1, EventV1, FrozenMapping, SemanticEvidenceLevel, SemanticProvenanceV1,
)
from native_runner.phase_runtime import PhaseHookEvent, PhaseHookKind
from native_runner.rich_telemetry_adapter import (
    RichCombatDeploymentContext, RichDaggerDuchessRuntimeTelemetry, RichRoyalChefRuntimeTelemetry,
    bind_rich_telemetry,
)
from native_runner.training.tracking import AvailabilityIndex, PublicCardState


# Only these value records can be constructed from disk. Preserve key types
# (including entity tuples), enum identity and bounded event windows.
_RECORDS = {cls.__name__: cls for cls in (
    CombatEventKind, CombatEventV1, EventV1, SemanticEvidenceLevel, SemanticProvenanceV1,
    ActionV1, ActionKind, TargetKind, _PendingRecord, _PendingAbilityRecord,
    _CombatEvolutionEntity, RichCombatDeploymentContext, CausalGroupKind, CausalGroupRefV1,
    PhaseHookEvent, PhaseHookKind, RichDaggerDuchessRuntimeTelemetry, RichRoyalChefRuntimeTelemetry, AvailabilityIndex, PublicCardState,
)}
_COLLECTIONS = {cls.__name__: cls for cls in (tuple, list, set, frozenset)}


def _pack(x):
    if type(x) in (int, str, bool, float, type(None)):
        return x
    if isinstance(x, (dict, FrozenMapping)):
        return ["map", *[[_pack(k), _pack(v)] for k, v in x.items()]]
    if isinstance(x, deque):
        return ["queue", x.maxlen, *map(_pack, x)]
    name = type(x).__name__
    if name in _COLLECTIONS:
        return [name, *map(_pack, x)]
    if _RECORDS.get(name) is not type(x):
        raise ValueError(f"Unknown history record {name}")
    if isinstance(x, Enum):
        return [name, x.value]
    return [name, *[_pack(getattr(x, f.name)) for f in fields(x) if f.init]]


def _unpack(x):
    if not isinstance(x, list):
        return x
    tag, *items = x
    if tag == "map":
        return {_unpack(k): _unpack(v) for k, v in items}
    if tag == "queue":
        return deque(map(_unpack, items[1:]), maxlen=items[0])
    if tag in _COLLECTIONS:
        return _COLLECTIONS[tag](map(_unpack, items))
    cls = _RECORDS[tag]
    if issubclass(cls, Enum):
        return cls(*items)
    return cls(**{f.name: _unpack(v) for f, v in zip(
        (f for f in fields(cls) if f.init), items, strict=True)})


_TRACKER = """tick elixir elixir_bounds _observing_owner _card_states _seen_events
_revealed_card_order _ability_activated_tick _ability_activated_tick_by_source
_ability_card_by_source _ability_charge_state_by_source _ability_activation_identities
_ability_exact_spend_identities _ready""".split()
_TENSOR = "_opponent_revealed _opponent_evolution_revealed _last_tensorized_tick".split()
_ENV = """_pending _pending_abilities _tower_object_keys _activated_king_tower_ids _tower_troop_runtime_carry
_events _revealed _entity_birth _combat_native_entity_ids _combat_evolution_entities
_causal_group_by_entity _combat_event_kind_by_sequence _combat_next_sequence
_phase_events_by_entity _entity_velocity""".split()


def _select(obj, keys):
    return {key: getattr(obj, key) for key in keys}


def before_observation(view):
    tensor = view.tensorizer
    tracker = _select(tensor.tracker, _TRACKER)
    tracker["_seen_events"] = {k for k in tracker["_seen_events"] if k[0] >= tracker["tick"]}
    return _pack([tracker, _select(tensor, _TENSOR)])


def encode(tick, views, prior, state):
    records = [[old, _pack(_select(v.environment, _ENV)), _pack(v.last_actions)] for old, v in zip(prior, views, strict=True)]
    raw = json.dumps(records, separators=(",", ":"), allow_nan=False).encode()
    body = base64.b64encode(zlib.compress(raw, 3)).decode()
    return dict(body=body, digest=_digest(tick, body, state))


def _digest(tick, body, state):
    return hashlib.sha256(f"{tick}:{body}:{state}".encode()).hexdigest()


def validate(tick, record, state):
    if record["digest"] != _digest(tick, record["body"], state):
        raise ValueError("invalid environment checkpoint")


def _apply(obj, keys, values):
    for key in keys:
        setattr(obj, key, values[key])


def restore(views, frame, record):
    records = json.loads(zlib.decompress(base64.b64decode(record["body"], validate=True)))
    for view, (prior, history, actions) in zip(views, records, strict=True):
        tracker, tensor = _unpack(prior)
        _apply(view.tensorizer.tracker, _TRACKER, tracker)
        _apply(view.tensorizer, _TENSOR, tensor)
        env = view.environment
        _apply(env, _ENV, _unpack(history))
        view.last_actions = _unpack(actions)
        view.tensorizer.record_submissions(view.last_actions)
        view.native.capture = frame
        raw = frame["ordinary"]
        rich = bind_rich_telemetry(raw, frame["rich"])
        env._raw = raw
        env._invalidate_rich_cache()
        env._prime_rich_cache(raw, rich)
        ctx = env._rich_context(raw)
        snap = ctx.snapshot
        # The snapshot already contains changes through A. Use it as the
        # comparison baseline for A+5 without emitting those changes twice.
        env._previous_entities = env._raw_entity_map(raw, rich_context=ctx)
        env._previous_towers = {t.entity_id: t for t in env._extract_towers(raw, rich_context=ctx)}
        env._previous_rich_objects = {cid: snap.objects_by_key[k] for k, cid in ctx.canonical_ids.items()
                                      if k in ctx.visible_keys}
        env._previous_player_runtime = dict(snap.players)
        bind_events(env, snap, frame["tick"])
        view.observation = env.observe(owner=view.actor, policy_features_only=True)
        view.batch = view.tensorizer.tensorize(view.observation)


def bind_events(env, snap, through):
    """Keep history but switch ring coordinates at a world boundary."""
    identity = (snap.generation, snap.state_epoch)
    env._tower_troop_runtime_carry = {k: ((*identity, old[2]), value)
                                      for k, (old, value) in env._tower_troop_runtime_carry.items()}
    for kind, envelope in (("combat", snap.combat_events), ("phase", snap.phase_runtime),
                           ("visibility", snap.visibility_runtime), ("remaining", snap.remaining_runtime)):
        start = None
        if envelope is not None:
            window = envelope.window if kind == "phase" else envelope
            start = window.next_sequence
            for event in reversed(envelope.events):
                if event.tick <= through:
                    break
                start = event.sequence
            if kind == "combat":
                delta = start - env._combat_next_sequence
                env._combat_event_kind_by_sequence = {
                    k + delta: v for k, v in env._combat_event_kind_by_sequence.items()}
            if kind == "remaining":
                env._remaining_rejected_count_baseline = envelope.rejected_count
        setattr(env, f"_{kind}_event_identity", identity if envelope is not None else None)
        setattr(env, f"_{kind}_next_sequence", start)


def attach_live(views, frame):
    snap = bind_rich_telemetry(frame["ordinary"], frame["rich"])
    for view in views:
        env = view.environment
        bind_events(env, snap, env.raw_observation["tick"])
