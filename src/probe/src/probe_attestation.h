#pragma once

#include <cstddef>

namespace crprobe {

// Serializes {"ok":true,"attestation":{...}} with the exact field set and
// attestation_digest of RunnerAttestationV1 (canonical_json(identity_dict)).
// Field values come from probe_engine_bridge.h; with no engine attached every
// engine/content field is empty and production_ready is false.
bool format_attestation_response(char *response, std::size_t response_size);

struct EngineIdentity;

// C04: the full runner identity Android's collect_runner_attestation returns
// (libg + content_*). engine_identity() intentionally leaves the content
// fields to this TU; this exposes the same real-bundle values to callers that
// must evaluate the cold-clone admission on a live frame. It reuses the
// existing bundle/overlay probe and inspect_content_runtime predicate; it
// adds no identity source and synthesizes nothing. Fields stay empty/false
// when the files are absent or the image is not attached.
bool engine_content_identity(EngineIdentity *out);


// On Mach-O the whole-file SHA-256 cannot be fixed at build time because the
// bundle seal rewrites the image's own code signature (probe_image_digest.h
// documents the fixed-point failure); this returns the signature-excluded
// digest of the located main image instead. The expected value comes only
// from the shipped firstlight/runner_identity.json, never from this live
// observation. `out` is set empty and false is returned when the image is
// not located or its Mach-O cannot be parsed, so admission stays closed.
bool engine_image_normalized_digest(char out[65]);

// C13 install -> latch -> serve.  The bootstrap calls this exactly once,
// AFTER every install and BEFORE server_start.  The first call computes the
// v2 carrier/capability snapshot and publishes it; later calls are no-ops
// (single writer, immutable for the process).  Returns true when the latch
// is closed.
bool latch_runner_carriers();

// True once latch_runner_carriers() has published the snapshot.  serve/attest
// must fail closed while this is false: a partial carrier snapshot must never
// be frozen into the process digest.
bool runner_carrier_latch_ready();

// Android cr_replay_probe.cpp:1758-1767 release_json_object: the parsed root's
// first word is its vtable and slot 1 is the engine destructor.  Declared here
// so the bridge parse paths call this named unit instead of a duplicate body.
void release_json_object(void *object);

}  // namespace crprobe
