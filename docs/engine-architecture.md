# Engine architecture

```mermaid
flowchart TB
  subgraph App[FL Royale iOS]
    Match[Offline match controller]
    Replay[Native replay controller]
    Review[Replay analysis and takeover]
    Policy[Everlight policy]
    Match <-->|seat view and actions| Policy
    Review <-->|seat view and actions| Policy
    Review -->|checkpoint for exact seek| Replay
  end

  subgraph Core[Reusable simulation boundary]
    Caller[Caller or optional Rollout scheduler]
    World[World: independent match state]
    Caller <-->|ticks, actions, observations| World
  end

  Runtime[Native CR engine and matching game content]
  Match -->|drives live match| Runtime
  Replay -->|drives visible playback| Runtime
  Review -->|drives private analysis| Runtime
  World -->|owns a private match instance| Runtime
```

The app owns presentation and playback. On a comparison-strip seek between native checkpoints, it advances a private instance to the selected tick and supplies the resulting checkpoint to the native replay controller. An exact checkpoint hit goes straight to the native selector. [Seek implementation](../src/probe/src/probe_replay_seek.inc)

For extraction, `World` is the in-process C++ boundary for match state and native ticks. A caller can drive it directly or hand it to `Rollout`. Both still require the project’s native engine bindings and matching game content. Runtime setup is covered by the [product build guide](../BUILD-PRODUCT.md).

## Interface definitions

| Interface | Contract |
| --- | --- |
| `World::open(body, summary)` | Create a private world at tick 0 from native replay and summary JSON. Replay commands are preloaded for both seats. |
| `capture(manager, seats, out)`, `save(out)`, `restore(snapshot)`, `fork_current(manager, seats)` | Capture or restore a `Snapshot{tick, bytes, preloaded}`. Capture from a live manager only at a paused step boundary. Restore or fork creates a separate world in the same running engine and content. Snapshot bytes contain private engine state. |
| `tick()`, `terminal()`, `step()` | Read the current tick or terminal flag. A successful step advances exactly one native tick. A failed native advance retires the copy. |
| `observe(frame)`, `read_plays(cursor, json)` | Read an atomic observation at the current tick, before seat filtering, or read new play records with a per-consumer cursor. Start a fresh cursor for a restored world. |
| `release_preload(seats)`, `submit(seat, action)` | Clear unsubmitted future replay commands for the seats being taken over. Submit a hand slot, expected card, location and positive delay in ticks, or use slot `-1` for an ability. Seats `0` and `1` are blue and red. Submission reports `accepted`, `stale` or `rejected` and leaves the clock at the current tick. |
| `Rollout::takeover(blue, red)`, `advance_to(tick)` | Let optional per-seat streams supply actions while `Rollout` drives the world. A pending stream pauses advancement. The caller receives `reached`, `ended`, `waiting`, `stale` or `failed`. |

[World and data types](../src/probe/src/probe_simulation.h) · [Rollout and stream types](../src/probe/src/probe_rollout.h)

For Python integrations with the native runner, [`NativeClashEnv`](../src/runtime/python/native_runner/cr_native_env.py) provides native tick and observation calls. [`BattleEnvV1`](../src/runtime/python/native_runner/battle_env.py) provides `reset`, `step` and per-seat policy views.
