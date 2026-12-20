"""FirstLight yes-delay public Evo descriptor through the live device frame."""

import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'src/runtime/python'))

from chef_fixtures import MatchConfig, SEMANTIC_BASELINE_DECK, _ordinary, _rich
from mobile_fair_app import DeviceNative
from native_runner.battle_env import BattleEnvError, BattleEnvV1
from native_runner.rich_telemetry_adapter import COMBAT_CONSUME_CARD_HOOK_OFFSET


SKELETONS = 26_000_010
EVOLVED_SKELETONS = 202_000_010
HUMAN_DECK = (SKELETONS, *SEMANTIC_BASELINE_DECK[:7])


def public_evo_play(ordinary, form_id):
    absent = dict(
        validated=True, present=False, nativeObjectId=None, entityKey=None,
        owner=None, objectIndex=None, secondaryIndex=None, cardId=None,
        objectKind=None, position=None, visibilityValidated=False, invisibleCount=None,
    )
    return {
        'sequence': 1, 'tick': 93, 'generation': ordinary['generation'],
        'stateEpoch': ordinary['stateEpoch'], 'kind': 'card_play',
        'hookOffset': COMBAT_CONSUME_CARD_HOOK_OFFSET, 'callerOffset': None,
        'causeSequence': None, 'pool': 'none', 'terminalReason': 'none', 'lethal': False,
        'deploymentContext': {
            'deploymentSequence': 1, 'owner': 0, 'playedCardGlobalId': SKELETONS,
            'effectiveCardGlobalId': form_id, 'cardParameter': (1 << 28) | (1 << 22) | 1,
            'deckSlot': 0, 'cost': 1, 'formCode': 1, 'formName': 'EvoForm',
            'consumeHookOffset': COMBAT_CONSUME_CARD_HOOK_OFFSET,
        },
        **dict.fromkeys(('target', 'immediateSource', 'source', 'projectile', 'related',
                         'routeSourceBefore', 'routeTargetBefore', 'routeSourceAfter', 'routeTargetAfter'), absent),
        **dict.fromkeys(('requestedAmount', 'actualAmount', 'preHp', 'postHp',
                         'preBuiltInShield', 'postBuiltInShield', 'preBuffShield', 'postBuffShield',
                         'destinationBefore', 'destinationAfter')),
    }


class NativeEvoFrames:
    def __init__(self, form_id):
        self.form_id = form_id

    def nextFrame(self, generation, tick):
        ordinary = _ordinary()
        ordinary.update(tick=tick or 90, generation=generation)
        player = ordinary['players'][0]
        player['deck'] = [dict(deckSlot=slot, cardId=card) for slot, card in enumerate(HUMAN_DECK)]
        player['cycle'] = player['deck'][4:]
        player['nextCard'] = player['deck'][4]
        rich = _rich(ordinary)
        combat = rich['combatEvents']
        combat.update(hookSetAttested=True, hookSetInstalled=True)
        combat['capability']['status'] = 'derived'
        if ordinary['tick'] >= 93:
            combat.update(nextSequence=2, events=[public_evo_play(ordinary, self.form_id)])
        return json.dumps({'tick': ordinary['tick'], 'ordinary': ordinary, 'rich': rich})


class EverlightPublicEvolutionTest(unittest.TestCase):
    def reset(self, form_id):
        native = DeviceNative(1, NativeEvoFrames(form_id), everlight=True)
        env = BattleEnvV1(native=native, ruleset_id='b' * 64, include_native_digest=False,
                          delay_aware_legality=True)
        observations, _ = env.reset(
            match_config=MatchConfig(deck0=HUMAN_DECK, deck1=SEMANTIC_BASELINE_DECK,
                                     deck0_form_availability=(1, 0, 0, 0, 0, 0, 0, 0)),
            options={'render_mode': 'native-render', 'decision_ticks': 5, 'event_driven_decisions': False},
        )
        return env, observations

    @staticmethod
    def policy_frame(env):
        observations, *_ = env.step({}, record_trace=False, observation_owners=(1,), policy_features_only=True)
        return observations[1]

    def test_first_public_evo_play_uses_consumed_descriptor_with_private_runtime_absent(self):
        env, observations = self.reset(EVOLVED_SKELETONS)
        before = observations[1]
        self.assertEqual(before.players[0].revealed_cards, ())
        self.assertEqual(before.players[0].hand, ())
        self.assertEqual(before.players[0].evolution_runtime_states, ())

        after = self.policy_frame(env)
        played, = [event for event in after.events if event.event_type == 'action_executed']
        self.assertEqual((played.owner, played.tick, played.card_id), (0, 93, SKELETONS))
        self.assertEqual(played.data['effective_card_id'], SKELETONS)
        self.assertEqual(played.data['native_effective_card_id'], EVOLVED_SKELETONS)
        self.assertEqual(played.data['played_form'], 'EvoForm')
        self.assertNotIn('deck_slot', played.data)
        self.assertNotIn('card_parameter', played.data)
        self.assertEqual(after.players[0].revealed_cards, (SKELETONS,))
        self.assertEqual(after.players[0].hand, ())
        self.assertEqual(after.players[0].evolution_runtime_states, ())
        self.assertEqual(after.pending_actions, ())
        self.assertEqual([event for event in self.policy_frame(env).events
                          if event.event_type == 'action_executed'], [played])

    def test_public_evo_cannot_rebind_a_known_form_of_another_card(self):
        env, _ = self.reset(203_000_034)  # Already the Hero form of another card.
        with self.assertRaisesRegex(BattleEnvError, 'multiple base card identities'):
            self.policy_frame(env)
