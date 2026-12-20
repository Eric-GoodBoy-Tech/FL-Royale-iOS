"""Exercise the product's policy-only observation after a native receipt."""

import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'src/runtime/python'))

from chef_fixtures import MatchConfig, SEMANTIC_BASELINE_DECK, _ordinary, _rich, build_card_catalog
from mobile_fair_app import DeviceNative, _everlight_rendered_actions
from native_runner.battle_env import BattleEnvV1
from native_runner.contracts import ActionV1


class RenderedFrames:
    """Inject exact native frames and queue receipts at the Python runtime boundary."""

    def __init__(self):
        self.queued = None

    def nextFrame(self, generation, tick):
        ordinary = _ordinary()
        ordinary.update(tick=tick or 90, generation=generation)
        if self.queued:
            hand_index, execute_tick = self.queued
            if ordinary['tick'] >= execute_tick:
                player = ordinary['players'][1]
                replacement = player['deck'][4]
                card_id = replacement['cardId']
                cost = int(build_card_catalog().by_id[card_id].elixir_cost)
                player['hand'][hand_index] = dict(
                    replacement, handIndex=hand_index, commandCardId=card_id, cost=cost,
                    cardParameter=(cost << 28) | (5 << 22),
                )
                player['nextCard'] = player['deck'][5]
        rich = _rich(ordinary)
        combat = rich['combatEvents']
        combat.update(hookSetAttested=True, hookSetInstalled=True)
        combat['capability']['status'] = 'derived'
        return json.dumps({'tick': ordinary['tick'], 'ordinary': ordinary, 'rich': rich})

    def queueActionAfter(self, generation, observed, offset, hand, expected_card, *_args):
        receipt = json.loads(self.nextFrame(generation, observed))['ordinary']['players'][1]['hand'][hand]
        assert receipt['cardId'] == expected_card and offset == 21
        # The engine drains after the observation. Preserve the accepted tick.
        queued_tick = observed + 2
        execute_tick = queued_tick + offset
        self.queued = hand, execute_tick
        return json.dumps(dict(receipt, ok=True, queuedTick=queued_tick, executeTick=execute_tick,
                               formCode=0, formName='Basic'))

    def queueAction(self, generation, observed, execute_tick, hand, expected_card, *_args):
        receipt = json.loads(self.nextFrame(generation, observed))['ordinary']['players'][1]['hand'][hand]
        assert receipt['cardId'] == expected_card
        self.queued = hand, execute_tick
        return json.dumps(dict(receipt, ok=True, queuedTick=observed, executeTick=execute_tick,
                               formCode=0, formName='Basic'))


MATCH = MatchConfig(deck0=SEMANTIC_BASELINE_DECK, deck1=SEMANTIC_BASELINE_DECK)
OPTIONS = {'render_mode': 'native-render', 'decision_ticks': 5, 'event_driven_decisions': False}


class EverlightPendingObservationTest(unittest.TestCase):
    def environment(self, *, everlight):
        native = DeviceNative(1, RenderedFrames(), everlight=everlight)
        env = BattleEnvV1(native=native, ruleset_id='b' * 64, include_native_digest=False,
                          delay_aware_legality=everlight)
        env.reset(match_config=MATCH, options=OPTIONS)
        return env

    @staticmethod
    def play(hand=0):
        return ActionV1.play(1, hand, (8, 23), execute_offset_ticks=1, next_decision_ticks=5)

    @staticmethod
    def policy_frame(env, action=()):
        actions = {1: action} if action else {}
        observations, *_ = env.step(actions, record_trace=False, policy_features_only=True)
        return observations

    def test_relative_receipt_is_actor_private_until_settled_and_reset_clears_it(self):
        env = self.environment(everlight=True)
        observations = self.policy_frame(env, _everlight_rendered_actions((self.play(),)))
        for tick in (95, 100, 105, 110):
            with self.subTest(tick=tick):
                actor = observations[1]
                self.assertEqual(actor.tick, tick)
                self.assertEqual(observations[0].pending_actions, ())
                self.assertEqual(len(actor.pending_actions), 1)
                pending, = actor.pending_actions
                self.assertEqual(pending.action.card_id, SEMANTIC_BASELINE_DECK[0])
                self.assertEqual(pending.action.target_grid, (8, 23))
                self.assertEqual((pending.requested_tick, pending.expected_execution_tick), (90, 113))
                self.assertEqual(pending.status, 'queued')
                self.assertFalse(actor.action_mask.hand_slots[0])
            observations = self.policy_frame(env)
        self.assertEqual(observations[1].tick, 115)
        self.assertEqual(observations[1].pending_actions, ())
        self.assertIn(SEMANTIC_BASELINE_DECK[0], observations[0].players[1].revealed_cards)

        observations = self.policy_frame(env, _everlight_rendered_actions((self.play(1),)))
        self.assertEqual(len(observations[1].pending_actions), 1)
        env.native = DeviceNative(2, RenderedFrames(), everlight=True)
        env.reset(match_config=MATCH, options=OPTIONS)
        observations = self.policy_frame(env)
        self.assertEqual(observations[1].pending_actions, ())

    def test_legacy_policy_frame_keeps_pending_out_of_the_fast_path(self):
        env = self.environment(everlight=False)
        play = ActionV1.play(1, 0, (8, 23), execute_offset_ticks=10, next_decision_ticks=5)
        observations = self.policy_frame(env, play)
        self.assertEqual(observations[1].pending_actions, ())
        self.assertEqual(len(env.observe(owner=1).pending_actions), 1)
