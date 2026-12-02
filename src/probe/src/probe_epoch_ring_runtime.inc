// iOS port of Android native_runner/probe/epoch_ring.h (25-89) and
// native_runner/probe/event_ring_json.h (12-62).
//
// Inclusion contract (probe_observe_telemetry.inc):
//   * included AFTER the TelemetryRing<Record,Capacity> declaration and the
//     per-ring globals;
//   * TelemetryRing owns the epoch surface (begin/reject/publish/identity/
//     snapshot/read), these free functions are the ledger-named entry points
//     used by the producers and by the envelope writers;
//   * nothing here patches engine text: begin() is the cold lifecycle
//     boundary already driven by telemetry_observe_capture().
//
// The Android ring publishes a pointer-free record, then re-checks the
// published sequence on both sides of the copy. The iOS port keeps the same
// contract: a reader can only observe a complete old epoch or a complete new
// one, because identity is invalidated while the epoch fields/counters are
// rewritten.

struct TelemetryRingSnapshot {
  bool identity = false;
  std::uint64_t next = 1;
  std::uint64_t first = 1;
  std::uint64_t oldest = 1;
  std::uint64_t overflow = 0;
  std::uint64_t rejected = 0;
};

struct EventRingDescriptor {
  const char *schema = nullptr;
  const char *source = nullptr;
  const char *validation = nullptr;
};

// Android epoch_ring.h:25-40 (begin). A lifecycle reset drains publishers,
// takes the epoch lock, publishes an INVALID identity, rewrites
// first/overflow/rejected, then publishes the new identity.

// storage, not a hook). The live begin boundary is telemetry_observe_capture
// (probe_observe_telemetry.inc:616-644), which begins a ring only when its
// generation/state_epoch changes. This named entry is the ledger-named port
// of the same unit, so it delegates to the class body instead of carrying a
// second copy that could drift (the copy omitted oldest_retained/active and
// would leave a begun ring unable to report or admit records).
template <typename Record, std::uint32_t Capacity>
void telemetry_ring_begin(TelemetryRing<Record, Capacity> &ring, std::uint64_t generation,
                          std::uint64_t state_epoch) {
  ring.begin(generation, state_epoch);
}


// platforms; the live reject sites are the phase/action/character/special/
// remaining producers (e.g. probe_observe_telemetry.inc:709-759,
// probe_action_movement_runtime_telemetry_runtime.inc:63); this wrapper has
// no live caller and mirrors the class reject body.
template <typename Record, std::uint32_t Capacity>
void telemetry_ring_reject(TelemetryRing<Record, Capacity> &ring, std::uint64_t generation,
                           std::uint64_t state_epoch) {
  ring.reject(generation, state_epoch);
}

// Android epoch_ring.h:49-64 (publish). Delegates to TelemetryRing::publish(Record)
// (probe_observe_telemetry.inc), which assigns the sequence first, copies the
// complete record and only then stores the release marker, exactly like Android.

// record publishers (character_state :46, action_movement :71,
// special_movement :41, remaining :421); lifecycle is per published record.
template <typename Record, std::uint32_t Capacity>
std::uint64_t telemetry_ring_publish_record(TelemetryRing<Record, Capacity> &ring, std::uint64_t generation,
                                            std::uint64_t state_epoch, Record record) {
  record.generation = generation;
  record.state_epoch = state_epoch;
  return ring.publish(record);
}

// Android epoch_ring.h:66-76 (snapshot).
template <typename Record, std::uint32_t Capacity>
TelemetryRingSnapshot telemetry_ring_snapshot(const TelemetryRing<Record, Capacity> &ring, std::uint64_t generation,
                                              std::uint64_t state_epoch) {
  TelemetryRingSnapshot snapshot;
  snapshot.identity = ring.identity(generation, state_epoch);
  snapshot.next = ring.next_sequence.load(std::memory_order_acquire);
  snapshot.first = snapshot.identity ? ring.epoch_first.load(std::memory_order_acquire) : snapshot.next;
  snapshot.oldest = snapshot.next > snapshot.first + Capacity ? snapshot.next - Capacity : snapshot.first;
  snapshot.overflow = snapshot.identity ? ring.overflow.load(std::memory_order_acquire) : 0;
  snapshot.rejected = snapshot.identity ? ring.rejected.load(std::memory_order_acquire) : 0;
  return snapshot;
}

// Android epoch_ring.h:78-89 (read): the sequence must still be the published
// one, the record must carry the same identity and must not be newer than the
// observation tick. The sequence is re-read after the copy.
template <typename Record, std::uint32_t Capacity>
bool telemetry_ring_read(const TelemetryRing<Record, Capacity> &ring, std::uint64_t sequence,
                         std::uint64_t generation, std::uint64_t state_epoch, std::int32_t tick, Record *result) {
  if (sequence == 0 || result == nullptr) return false;
  const std::uint32_t index = static_cast<std::uint32_t>((sequence - 1) % Capacity);
  if (ring.published_sequence[index].load(std::memory_order_acquire) != sequence) return false;
  *result = ring.records[index];
  return result->sequence == sequence && result->generation == generation && result->state_epoch == state_epoch &&
         result->tick <= tick && ring.published_sequence[index].load(std::memory_order_acquire) == sequence;
}

// Android event_ring_json.h:12-41 (header). install=none on both platforms
// (pure encoder). Live consumer: write_character_envelope
// (probe_observe_telemetry.inc:1464) reaches this through
// append_epoch_ring_events below, the same call path Android's
// append_character_state_runtime_events_json uses
// (character_state_runtime_telemetry.inc:168).
// The enclosing rich writer emits the field name. This encoder starts the
// value at the current offset, as in the Android event-ring header.
bool append_event_ring_header(JsonWriter &json, const TelemetryRingSnapshot &state,
                              const EventRingDescriptor &descriptor, std::uint64_t generation,
                              std::uint64_t state_epoch, std::int64_t tick, std::size_t capacity, bool attested,
                              bool installed) {
  json.begin_object();
  json.field("ok", true);
  json.field("schema", descriptor.schema);
  json.field("generation", generation);
  json.field("stateEpoch", state_epoch);
  json.field("observationTick", tick);
  json.field("capacity", static_cast<long long>(capacity));
  json.field("hookSetAttested", attested);
  json.field("hookSetInstalled", installed);
  json.begin_object("capability");
  json.field("status", installed && state.identity ? "derived" : "unavailable");
  json.field("source", descriptor.source);
  json.field("validation", descriptor.validation);
  json.field("confidence", "high");
  json.field("failClosed", true);
  json.end_object();
  json.field("epochFirstSequence", state.first);
  json.field("oldestRetainedSequence", state.oldest);
  json.field("nextSequence", state.next);
  json.field("overflowCount", state.overflow);
  json.field("rejectedCount", state.rejected);
  json.field("sequenceGapBeforeOldest", state.oldest > state.first);
  json.field("complete", installed && state.identity && state.rejected == 0);
  json.begin_array("events");
  return json.good();
}

// Android event_ring_json.h:43-62 (events). The encoder writes one element
// and returns false on refusal; a garbled slot aborts the whole envelope.
// Live consumer: write_character_envelope (probe_observe_telemetry.inc:1464),
// per response envelope. The scan starts at state.oldest exactly as Android
// :54, so an overflowed ring resumes at its retained boundary, not at first.
template <typename Record, std::uint32_t Capacity, typename Encoder>
bool append_epoch_ring_events(const TelemetryRing<Record, Capacity> &ring, const EventRingDescriptor &descriptor,
                              std::uint64_t generation, std::uint64_t state_epoch, std::int64_t tick, bool attested,
                              bool installed, JsonWriter &json, Encoder encode) {
  const TelemetryRingSnapshot state = telemetry_ring_snapshot(ring, generation, state_epoch);
  if (!append_event_ring_header(json, state, descriptor, generation, state_epoch, tick, Capacity, attested,
                                installed)) {
    return false;
  }
  bool first = true;
  for (std::uint64_t sequence = state.oldest; state.identity && sequence < state.next; ++sequence) {
    Record record;
    if (!telemetry_ring_read(ring, sequence, generation, state_epoch, tick, &record) ||
        !encode(json, record, first)) {
      return false;
    }
    first = false;
  }
  json.end_array();
  json.end_object();
  return json.good();
}
