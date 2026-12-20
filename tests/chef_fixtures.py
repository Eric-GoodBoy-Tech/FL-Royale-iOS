"""Synthetic wire fixtures adapted from FirstLight_CR 4c82496ad5af49a3c7ea2392f26ff7bac33d9707.
Source: native_runner/tests/test_battle_env_rich_telemetry.py (blob a54eb54db548f23f8da1671001aec43270e1653d).
These are offline fixtures, not captured native evidence. No engine is launched.
"""
from __future__ import annotations
from copy import deepcopy
from functools import lru_cache
from native_runner.battle_env import BattleEnvV1, TOWER_LAYOUT
from native_runner.card_logic import build_static_card_logic_catalog
from native_runner.card_specs import build_card_catalog
from native_runner.effect_catalog import build_effect_catalog
from native_runner.match_factory import MatchConfig
from native_runner.rich_telemetry_adapter import RuntimeEffectCatalog
from native_runner.semantic_subset import SEMANTIC_BASELINE_DECK

def _players() -> list[dict[str, object]]:
    card_specs = build_card_catalog().by_id
    return [
        {
            "owner": owner,
            "accountId": 100 + owner,
            "elixirRaw": 60_000,
            "crownsRaw": 0,
            "hand": [
                {
                    "handIndex": index,
                    "deckSlot": index,
                    "cardId": card_id,
                    "commandCardId": card_id,
                    "cost": int(card_specs[card_id].elixir_cost or 0),
                    "cardParameter": (
                        int(card_specs[card_id].elixir_cost or 0) << 28
                    )
                    | ((index + 1) << 22),
                }
                for index, card_id in enumerate(SEMANTIC_BASELINE_DECK[:4])
            ],
            "nextCard": {"cardId": SEMANTIC_BASELINE_DECK[4]},
            "deck": [
                {"deckSlot": index, "cardId": card_id}
                for index, card_id in enumerate(SEMANTIC_BASELINE_DECK)
            ],
            "cycle": [
                {"cardId": card_id} for card_id in SEMANTIC_BASELINE_DECK[4:]
            ],
        }
        for owner in (0, 1)
    ]

def _ordinary() -> dict[str, object]:
    objects: list[dict[str, object]] = [
        {
            "slot": slot,
            "nativeObjectId": 5_000_000 + slot,
            "objectIndex": 100 + slot,
            "secondaryIndex": 0,
            "owner": owner,
            "cardId": -1,
            "x": x,
            "y": y,
            "targetX": x,
            "targetY": y,
            "hp": 3_000,
            "maxHp": 3_000,
        }
        for slot, (_, owner, _, x, y) in enumerate(TOWER_LAYOUT)
    ]
    objects.extend(
        (
            {
                "slot": 6,
                "nativeObjectId": 5_000_006,
                "objectIndex": 10,
                "secondaryIndex": 0,
                "owner": 0,
                "cardId": SEMANTIC_BASELINE_DECK[0],
                "x": 8_000,
                "y": 12_000,
                "targetX": 8_500,
                "targetY": 20_000,
                "hp": 800,
                "maxHp": 1_000,
            },
            {
                "slot": 7,
                "nativeObjectId": 5_000_007,
                "objectIndex": 11,
                "secondaryIndex": 0,
                "owner": 1,
                "cardId": SEMANTIC_BASELINE_DECK[1],
                "x": 8_500,
                "y": 20_000,
                "targetX": 8_000,
                "targetY": 12_000,
                "hp": 700,
                "maxHp": 900,
            },
        )
    )
    return {
        "tick": 20,
        "generation": 3,
        "stateEpoch": 9,
        "count": len(objects),
        "returned": len(objects),
        "truncated": False,
        "objects": objects,
        "players": _players(),
        "queuedCommands": 0,
        "ended": False,
        "finalized": False,
        "crownsRaw": [0, 0],
    }

def _empty_combat_events(
    ordinary: dict[str, object],
) -> dict[str, object]:
    return {
        "ok": True,
        "schema": "native-combat-events.v1",
        "generation": ordinary["generation"],
        "stateEpoch": ordinary["stateEpoch"],
        "observationTick": ordinary["tick"],
        "capacity": 1024,
        "hookSetAttested": False,
        "hookSetInstalled": False,
        "capability": {
            "status": "unavailable",
            "source": "exact-build-native-hook-ring",
            "validation": "test-exact-build-guards",
            "confidence": "high",
            "failClosed": True,
        },
        "epochFirstSequence": 1,
        "oldestRetainedSequence": 1,
        "nextSequence": 1,
        "overflowCount": 0,
        "sequenceGapBeforeOldest": False,
        "rejectedCaptureCount": 0,
        "complete": True,
        "events": [],
    }

def _set_tower_troop_runtime(
    rich: dict[str, object],
    *,
    by_slot: dict[int, dict[str, object]],
) -> None:
    rich["provenance"]["towerTroopRuntime"] = {  # type: ignore[index]
        "status": "derived"
    }
    rich["capabilities"]["towerTroopRuntime"] = {  # type: ignore[index]
        "status": "derived"
    }
    for item in rich["objects"]:  # type: ignore[union-attr]
        item["towerTroopRuntime"] = by_slot.get(int(item["slot"]))
    rich["towerTroopRuntime"] = {
        "ok": True,
        "schema": "native-tower-troop-runtime.v1",
        "generation": rich["generation"],
        "stateEpoch": rich["stateEpoch"],
        "observationTick": rich["tick"],
        "hookSetAttested": True,
        "hookSetInstalled": True,
        "rejectedCount": 0,
        "complete": True,
    }

def _rich(ordinary: dict[str, object]) -> dict[str, object]:
    rich_objects: list[dict[str, object]] = []
    for raw in ordinary["objects"]:  # type: ignore[union-attr]
        item = dict(raw)
        entity_key = [item["owner"], -2, item["nativeObjectId"]]
        rich_objects.append(
            {
                "slot": item["slot"],
                "nativeObjectId": item["nativeObjectId"],
                "entityKey": entity_key,
                "owner": item["owner"],
                "cardId": item["cardId"],
                "dataGlobalId": 34_000_000 + int(item["slot"]),
                "x": item["x"],
                "y": item["y"],
                "targetX": item["targetX"],
                "targetY": item["targetY"],
                "objectIndex": item["objectIndex"],
                "secondaryIndex": item["secondaryIndex"],
                "hp": item["hp"],
                "maxHp": item["maxHp"],
                "shield": None,
                "targetEntityKey": None,
                "targetEntityValidated": False,
                "attackSequenceStage": None,
                "activeEffects": [],
                "invisibleCount": 0,
                "visibilityState": "visible",
                "projectile": None,
                "entityResourceRuntime": None,
                "periodicAttackModifierRuntime": None,
                "captureRuntime": None,
                "thresholdRelocationRuntime": None,
                "components": {
                    "valid": False,
                    "count": 0,
                    "capacity": 0,
                    "slots": [],
                },
            }
        )
    authoritative_fields = (
        "nativeObjectId",
        "dataGlobalId",
        "targetEntityKey",
        "shield.current",
        "shield.max",
        "attackSequenceStage",
        "activeEffects",
        "activeEffects.buffGlobalId",
        "activeEffects.name",
        "activeEffects.remainingMs",
        "activeEffects.sourceEntityKey",
        "invisibleCount",
        "projectile.dragStage",
        "entityResourceRuntime",
        "periodicAttackModifierRuntime",
        "captureRuntime",
        "thresholdRelocationRuntime",
    )
    authoritative_capabilities = (
        "targetEntity",
        "shield",
        "attackSequenceStage",
        "buffs",
        "invisibility",
    )
    return {
        "ok": True,
        "schema": "native-rich-telemetry.v3",
        "tick": ordinary["tick"],
        "generation": ordinary["generation"],
        "stateEpoch": ordinary["stateEpoch"],
        "count": len(rich_objects),
        "returned": len(rich_objects),
        "truncated": False,
        "objects": rich_objects,
        "provenance": {
            **{name: {"status": "authoritative"} for name in authoritative_fields},
            "entityKey": {"status": "derived"},
            "activeEffects.sourceEntityValidated": {"status": "derived"},
            "visibilityState": {"status": "derived"},
            **{
                name: {"status": "derived"}
                for name in (
                    "projectile",
                    "projectile.projectileDataGlobalId",
                    "projectile.sourceEntityKey",
                    "projectile.targetEntityKey",
                    "projectile.homingTargetEntityKey",
                    "projectile.destination",
                    "projectile.terminal",
                    "projectile.nativePhase",
                    "players.ownerRoot",
                    "players.abilityRuntime",
                    "players.abilityRuntime.buttonState",
                    "players.abilityRuntime.cooldown",
                    "players.abilityRuntime.charges",
                    "players.evolutionRuntime",
                    "players.evolutionRuntime.cycle",
                )
            },
            "players.evolutionRuntime.playedForm": {"status": "unavailable"},
        },
        "capabilities": {
            **{
                name: {"status": "authoritative"}
                for name in authoritative_capabilities
            },
            "projectile": {"status": "derived"},
            "abilityRuntime": {"status": "derived"},
            "evolutionRuntime": {"status": "derived"},
            "impact": {"status": "unavailable"},
        },
        "players": [
            {
                "owner": owner,
                "ownerRootValidated": False,
                "ownerEntityKey": None,
                "abilityRuntime": None,
                "evolutionRuntime": None,
            }
            for owner in (0, 1)
        ],
        "combatEvents": _empty_combat_events(ordinary),
    }

class _RichNativeStub:
    def __init__(
        self,
        ordinary: dict[str, object],
        rich: dict[str, object],
    ) -> None:
        self.ordinary = ordinary
        self.rich = rich
        self.observe_rich_calls = 0

    def create_match(self, _config: MatchConfig) -> dict[str, object]:
        return deepcopy(self.ordinary)

    def create_native_match(self, _config: MatchConfig) -> dict[str, object]:
        return deepcopy(self.ordinary)

    def observe_atomic(self) -> dict[str, object]:
        self.observe_rich_calls += 1
        return {"ordinary": deepcopy(self.ordinary), "rich": deepcopy(self.rich)}

    def digest(self) -> dict[str, str]:
        return {"digest": "rich-telemetry-unit-test"}

class _TransitionNativeStub(_RichNativeStub):
    def __init__(
        self,
        before: dict[str, object],
        before_rich: dict[str, object],
        after: dict[str, object],
        after_rich: dict[str, object],
    ) -> None:
        super().__init__(before, before_rich)
        self.after = after
        self.after_rich = after_rich
        self.advanced = False

    def step(self, _ticks: int) -> dict[str, object]:
        self.advanced = True
        return {"ok": True}

    def observe(self) -> dict[str, object]:
        return deepcopy(self.after if self.advanced else self.ordinary)

    def observe_atomic(self) -> dict[str, object]:
        self.observe_rich_calls += 1
        return {
            "ordinary": deepcopy(self.after if self.advanced else self.ordinary),
            "rich": deepcopy(self.after_rich if self.advanced else self.rich),
        }

@lru_cache(maxsize=1)
def _fresh_effect_catalog() -> RuntimeEffectCatalog:
    return RuntimeEffectCatalog.from_catalog(
        build_effect_catalog(build_static_card_logic_catalog())
    )

def _environment(native: _RichNativeStub, catalog) -> BattleEnvV1:
    return BattleEnvV1(
        native=native,  # type: ignore[arg-type]
        card_catalog=catalog,
        effect_catalog=_fresh_effect_catalog(),
        ruleset_id="b" * 64,
        warmup_ticks=0,
    )

def _reset(
    env: BattleEnvV1,
    *,
    match_config: MatchConfig | None = None,
):
    match = match_config or MatchConfig(
        deck0=SEMANTIC_BASELINE_DECK,
        deck1=SEMANTIC_BASELINE_DECK,
    )
    return env.reset(match_config=match)
