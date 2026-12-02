# Based on FirstLight CR (Apache-2.0).
# Modified for the FL Royale iOS port and source distribution.

"""Fail-closed binding between a live runner process and a RulesetManifest."""

from __future__ import annotations

from collections.abc import Mapping
from pathlib import Path
from typing import Any

from .contracts import (
    HOOK_CARRIERS,
    RUNNER_ATTESTATION_VERSION,
    RUNNER_ATTESTATION_VERSION_V2,
    STRONG_HOOK_CARRIERS,
    ContractError,
    RunnerAttestationV1,
    RunnerAttestationV2,
)
from .ruleset import RulesetManifestV1

RunnerAttestation = RunnerAttestationV1 | RunnerAttestationV2


class RunnerAttestationError(RuntimeError):
    """Raised when a live native process does not match its declared ruleset."""


def _unique_hash(files: Mapping[str, str], basename: str, *, group: str) -> str:
    matches = [str(digest) for name, digest in files.items() if Path(str(name)).name == basename]
    if len(matches) != 1:
        raise RunnerAttestationError(f"ruleset {group!r} must bind exactly one {basename}; found {len(matches)}")
    return matches[0]


def attestation_from_response(value: Mapping[str, Any]) -> RunnerAttestation:
    """Parse a v1 or v2 attestation; an unknown version is fail-closed."""

    raw = value.get("attestation", value)
    if not isinstance(raw, Mapping):
        raise RunnerAttestationError("native runner response has no attestation object")
    version = raw.get("version")
    try:
        if version == RUNNER_ATTESTATION_VERSION:
            return RunnerAttestationV1.from_mapping(raw)
        if version == RUNNER_ATTESTATION_VERSION_V2:
            return RunnerAttestationV2.from_mapping(raw)
    except (ContractError, TypeError, ValueError) as error:
        raise RunnerAttestationError(f"native runner returned an invalid attestation: {error}") from error
    raise RunnerAttestationError(f"unsupported runner attestation version: {version!r}")


def _config_value(manifest: RulesetManifestV1, *names: str) -> str:
    for name in names:
        value = manifest.config.get(name)
        if value is not None and str(value) != "":
            return str(value)
    return ""


def _manifest_carrier_map(manifest: RulesetManifestV1) -> dict[str, str] | None:
    raw = manifest.config.get("runtime_hook_carriers")
    if not isinstance(raw, Mapping):
        return None
    return {str(key): str(value) for key, value in raw.items()}


def _verify_carriers(
    actual: RunnerAttestation,
    manifest: RulesetManifestV1,
    expected_hook_carriers: Mapping[str, str] | None,
    strict_carriers: bool,
) -> None:
    """Consume `hook_carriers`; never decide from `hooks` alone.

    V1 has no carrier field, so a strict request over V1 is unsatisfiable.
    A non-strict request still compares an explicitly expected map, and a v2
    attestation always carries the structural hook/carrier agreement enforced by
    the contract.
    """

    expected = dict(expected_hook_carriers) if expected_hook_carriers is not None else _manifest_carrier_map(manifest)
    if isinstance(actual, RunnerAttestationV1):
        if strict_carriers or expected is not None:
            raise RunnerAttestationError("runner-attestation.v1 has no hook_carriers; carrier policy cannot be verified")
        return
    for name, carrier in actual.hook_carriers.items():
        if carrier not in HOOK_CARRIERS:
            raise RunnerAttestationError(f"{name}: unknown hook carrier {carrier!r}")
        if strict_carriers and carrier not in STRONG_HOOK_CARRIERS:
            raise RunnerAttestationError(
                f"{name}: strict carrier policy rejects {carrier!r}; expected one of "
                + ", ".join(sorted(STRONG_HOOK_CARRIERS))
            )
    if expected is None:
        if strict_carriers:
            raise RunnerAttestationError("strict carrier policy requires runtime_hook_carriers; refusing to skip")
        return
    if set(expected) != set(actual.hook_carriers):
        raise RunnerAttestationError("ruleset runtime_hook_carriers does not name exactly the runner hook set")
    mismatches = [
        f"{name}: expected {expected[name]}, got {actual.hook_carriers[name]}"
        for name in actual.hook_carriers
        if expected[name] != actual.hook_carriers[name]
    ]
    if mismatches:
        raise RunnerAttestationError("runner hook carriers do not match RulesetManifest: " + "; ".join(mismatches))


def _verify_v2_identity(
    actual: RunnerAttestationV2,
    manifest: RulesetManifestV1,
    *,
    expected_identity_scheme: str | None,
    runtime_image_uuid: str | None,
    runtime_package_name: str | None,
    runtime_abi: str | None,
    runtime_image_sha256: str | None,
    runtime_probe_sha256: str | None,
) -> None:
    expected_scheme = (
        expected_identity_scheme
        or _config_value(manifest, "runtime_identity_scheme")
        or actual.identity_scheme
    )
    if expected_scheme != actual.identity_scheme:
        raise RunnerAttestationError(
            f"runner identity scheme mismatch: expected {expected_scheme!r}, got {actual.identity_scheme!r}"
        )
    expected = {
        "content_fingerprint_sha256": _unique_hash(
            manifest.files.get("data", {}), "fingerprint.json", group="data"
        ),
        "content_assets_sha256": _unique_hash(manifest.files.get("visual", {}), "assets.scdb", group="visual"),
        "content_version": _config_value(manifest, "runtime_content_version"),
        "content_manifest_sha1": _config_value(manifest, "runtime_content_manifest_sha1"),
    }
    if actual.identity_scheme == "macho-lc-uuid":
        image_uuid = runtime_image_uuid or _config_value(manifest, "runtime_image_uuid")
        package_name = runtime_package_name or _config_value(manifest, "runtime_package_name")
        abi = runtime_abi or _config_value(manifest, "runtime_abi")
        image_sha256 = runtime_image_sha256 or _config_value(manifest, "runtime_image_sha256")
        probe_sha256 = runtime_probe_sha256 or _config_value(manifest, "runtime_probe_sha256")
        if not image_uuid or not package_name or not abi:
            raise RunnerAttestationError(
                "mach-o runner attestation requires expected runtime_image_uuid/runtime_package_name/runtime_abi"
            )
        if not image_sha256 or not probe_sha256:
            raise RunnerAttestationError(
                "mach-o runner attestation requires expected runtime_image_sha256/runtime_probe_sha256"
            )
        expected.update(
            {
                "image_uuid": image_uuid,
                "package_name": package_name,
                "abi": abi,
                "libg_sha256": image_sha256,
                "probe_sha256": probe_sha256,
                "libg_build_id": "",
            }
        )
    else:
        expected.update(
            {
                "libg_build_id": _config_value(manifest, "runtime_libg_build_id"),
                "libg_sha256": _unique_hash(manifest.files.get("engine", {}), "libg.so", group="engine"),
                "probe_sha256": _unique_hash(
                    manifest.files.get("simulator", {}), "libcrprobe.so", group="simulator"
                ),
                "image_uuid": "",
                "package_name": "nullsroyale.rel.free",
                "abi": "arm64-v8a",
            }
        )
    mismatches = [
        f"{name}: expected {expected_value}, got {getattr(actual, name)}"
        for name, expected_value in expected.items()
        if getattr(actual, name) != expected_value
    ]
    if mismatches:
        raise RunnerAttestationError("native runner does not match RulesetManifest: " + "; ".join(mismatches))


def verify_runner_attestation(
    attestation: RunnerAttestation | Mapping[str, Any],
    manifest: RulesetManifestV1,
    *,
    expected_identity_scheme: str | None = None,
    runtime_image_uuid: str | None = None,
    runtime_package_name: str | None = None,
    runtime_abi: str | None = None,
    runtime_image_sha256: str | None = None,
    runtime_probe_sha256: str | None = None,
    expected_hook_carriers: Mapping[str, str] | None = None,
    strict_carriers: bool = False,
) -> RunnerAttestation:
    """Require exact live identity from the process represented by ``manifest``."""

    actual = (
        attestation
        if isinstance(attestation, (RunnerAttestationV1, RunnerAttestationV2))
        else attestation_from_response(attestation)
    )
    if not actual.production_ready:
        raise RunnerAttestationError("native runner is not production-ready: content, hook, or hash gate failed")
    if isinstance(actual, RunnerAttestationV2):
        _verify_v2_identity(
            actual,
            manifest,
            expected_identity_scheme=expected_identity_scheme,
            runtime_image_uuid=runtime_image_uuid,
            runtime_package_name=runtime_package_name,
            runtime_abi=runtime_abi,
            runtime_image_sha256=runtime_image_sha256,
            runtime_probe_sha256=runtime_probe_sha256,
        )
    else:
        if expected_identity_scheme not in (None, "elf-build-id"):
            raise RunnerAttestationError("runner-attestation.v1 is elf-build-id only")
        if actual.package_name != "nullsroyale.rel.free" or actual.abi != "arm64-v8a":
            raise RunnerAttestationError(
                f"native runner package/ABI mismatch: {actual.package_name!r}/{actual.abi!r}"
            )
        expected = {
            "libg_sha256": _unique_hash(manifest.files.get("engine", {}), "libg.so", group="engine"),
            "probe_sha256": _unique_hash(manifest.files.get("simulator", {}), "libcrprobe.so", group="simulator"),
            "content_fingerprint_sha256": _unique_hash(
                manifest.files.get("data", {}), "fingerprint.json", group="data"
            ),
            "content_assets_sha256": _unique_hash(manifest.files.get("visual", {}), "assets.scdb", group="visual"),
            "content_version": _config_value(manifest, "runtime_content_version"),
            "content_manifest_sha1": _config_value(manifest, "runtime_content_manifest_sha1"),
            "libg_build_id": _config_value(manifest, "runtime_libg_build_id"),
        }
        mismatches = [
            f"{name}: expected {expected_value}, got {getattr(actual, name)}"
            for name, expected_value in expected.items()
            if getattr(actual, name) != expected_value
        ]
        visual_fingerprint = [
            str(digest)
            for name, digest in manifest.files.get("visual", {}).items()
            if Path(str(name)).name == "fingerprint.json"
        ]
        if visual_fingerprint and visual_fingerprint != [expected["content_fingerprint_sha256"]]:
            mismatches.append("ruleset visual/data fingerprint identities are missing or inconsistent")
        if mismatches:
            raise RunnerAttestationError("native runner does not match RulesetManifest: " + "; ".join(mismatches))
    _verify_carriers(actual, manifest, expected_hook_carriers, strict_carriers)
    return actual


def runner_hook_carriers_installed(
    attestation: RunnerAttestation, *, allow_probe_call: bool = True
) -> bool:
    """True only when every hook carrier is present at the requested strength."""

    if isinstance(attestation, RunnerAttestationV1):
        return False
    allowed = set(HOOK_CARRIERS) if allow_probe_call else set(STRONG_HOOK_CARRIERS)
    return all(carrier in allowed and carrier != "absent" for carrier in attestation.hook_carriers.values())


def evidence_compatible_runner_attestations(
    left: RunnerAttestation, right: RunnerAttestation
) -> bool:
    """Return whether two attestations may share incremental test evidence.

    Evidence compatibility is deliberately narrower than runtime identity:
    only the probe binary and its derived attestation digest may differ. The
    engine, content, package, ABI, protocol, capabilities, hook state,
    carriers, and production-readiness fields must remain byte-for-byte
    identical. V1 and V2 (and different identity schemes) are never compatible.
    """

    if not left.production_ready or not right.production_ready:
        return False
    if left.version != right.version or getattr(left, "identity_scheme", "") != getattr(
        right, "identity_scheme", ""
    ):
        return False
    ignored = {"attestation_digest", "probe_sha256"}
    left_fields = {key: value for key, value in left.to_dict().items() if key not in ignored}
    right_fields = {key: value for key, value in right.to_dict().items() if key not in ignored}
    return left_fields == right_fields
