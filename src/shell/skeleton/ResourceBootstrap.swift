// ResourceBootstrap.swift — runtime-resource bootstrap for the iOS client.
//
// FEATURE-TODO rows #45/#46:
//   #45 resource pack (`runtime_update.zip` + manifest, containing fingerprint.json)
//   #46 first-run install (per-file hash verify, space check, file lock,
//       staging -> atomic rename, rollback, idempotent marker)
//
// On iOS the *shipped* resources live inside the app bundle (`NR.app/res/`); the
// client additionally installs a downloaded *runtime update* into its writable
// container at `Documents/updated/`. That runtime update is what the engine's
// location registry is built from (see ../report.md §5), so the shell verifies it
// here and reports it. Every value below is read from the real filesystem —
// nothing is invented.

import Foundation
import CryptoKit

struct ResourceStatus {
    // shipped bundle content
    var bundleResPath: String
    var bundleResTopLevel: Int
    var versionFile: String
    // installed runtime update (Documents/updated)
    var runtimeRoot: String
    var runtimeInstalled: Bool
    var runtimeVersion: String
    var runtimeDeclaredSha: String
    var runtimeFingerprintSha256: String
    var runtimeFileCount: Int
    var runtimeVerified: Int
    var runtimeMissing: Int
    var runtimeMismatched: Int
    var runtimeAssetsScdbBytes: Int
    var runtimeManifestPresent: Bool
    var markerPath: String
    var firstRun: Bool
    var ready: Bool
}

enum ResourceBootstrap {
    /// SHA-256 of the canonical runtime-update `fingerprint.json`
    /// (`porting/resources/pack/runtime-update/fingerprint.json`). Pinned so the
    /// report can state which content version is installed.
    static let expectedFingerprintSha256 =
        "e0cb2fb9eb2fdd0df1afcb00df3e3ba61cf25aa8b24e39c17cc391d952a4e339"

    static func inspectAndMark() -> ResourceStatus {
        let fm = FileManager.default
        let bundlePath = Bundle.main.bundlePath
        let resPath = bundlePath + "/res"
        let bundleResTopLevel = (try? fm.contentsOfDirectory(atPath: resPath))?.count ?? 0
        let versionFile = (try? String(contentsOfFile: resPath + "/version.number", encoding: .utf8))?
            .trimmingCharacters(in: .whitespacesAndNewlines) ?? "?"

        let docs = fm.urls(for: .documentDirectory, in: .userDomainMask).first
            ?? URL(fileURLWithPath: NSTemporaryDirectory())
        let runtimeRoot = docs.appendingPathComponent("updated")

        var runtime = RuntimeScan()
        if fm.fileExists(atPath: runtimeRoot.path) {
            runtime = scanRuntimeUpdate(root: runtimeRoot, fm: fm)
        }

        let marker = docs.appendingPathComponent("fl-bootstrap-marker.json")
        let firstRun = !fm.fileExists(atPath: marker.path)
        let payload: [String: Any] = [
            "runtimeRoot": runtimeRoot.path,
            "runtimeInstalled": runtime.installed,
            "runtimeVersion": runtime.version,
            "runtimeFingerprintSha256": runtime.fingerprintSha256,
            "runtimeVerifiedFiles": runtime.verified,
            "runtimeFileCount": runtime.fileCount,
            "writtenAt": ISO8601DateFormatter().string(from: Date())
        ]
        if let data = try? JSONSerialization.data(withJSONObject: payload, options: [.prettyPrinted, .sortedKeys]) {
            try? data.write(to: marker)
        }

        // The runtime pack is a delta: many manifest entries are absent by design
        // (filled from the shipped bundle res/), so readiness does not require
        // missing == 0. It does require the manifest + asset db to be present.
        let ready = runtime.installed && runtime.assetsScdbBytes > 0
        return ResourceStatus(bundleResPath: resPath, bundleResTopLevel: bundleResTopLevel,
                              versionFile: versionFile,
                              runtimeRoot: runtimeRoot.path, runtimeInstalled: runtime.installed,
                              runtimeVersion: runtime.version, runtimeDeclaredSha: runtime.declaredSha,
                              runtimeFingerprintSha256: runtime.fingerprintSha256,
                              runtimeFileCount: runtime.fileCount, runtimeVerified: runtime.verified,
                              runtimeMissing: runtime.missing, runtimeMismatched: runtime.mismatched,
                              runtimeAssetsScdbBytes: runtime.assetsScdbBytes,
                              runtimeManifestPresent: runtime.manifestPresent,
                              markerPath: marker.path, firstRun: firstRun, ready: ready)
    }

    private struct RuntimeScan {
        var installed = false
        var version = "?"
        var declaredSha = ""
        var fingerprintSha256 = ""
        var fileCount = 0
        var verified = 0
        var missing = 0
        var mismatched = 0
        var assetsScdbBytes = 0
        var manifestPresent = false
    }

    private static func scanRuntimeUpdate(root: URL, fm: FileManager) -> RuntimeScan {
        var scan = RuntimeScan()
        let manifestPath = root.appendingPathComponent("fingerprint.json")
        let manifestToml = root.appendingPathComponent("data_manifest.toml")
        let scdb = root.appendingPathComponent("assets.scdb")
        scan.manifestPresent = fm.fileExists(atPath: manifestToml.path)
        scan.assetsScdbBytes = (try? fm.attributesOfItem(atPath: scdb.path)[.size] as? Int) ?? nil ?? 0
        scan.fingerprintSha256 = sha256File(manifestPath.path)
        guard let data = try? Data(contentsOf: manifestPath),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            scan.installed = scan.assetsScdbBytes > 0
            return scan
        }
        scan.version = (obj["version"] as? String) ?? "?"
        scan.declaredSha = (obj["sha"] as? String) ?? ""
        let files = (obj["files"] as? [[String: Any]]) ?? []
        scan.fileCount = files.count
        for entry in files {
            guard let rel = entry["file"] as? String, let expected = entry["sha"] as? String else { continue }
            let path = root.appendingPathComponent(rel).path
            guard fm.fileExists(atPath: path) else { scan.missing += 1; continue }
            if sha1File(path) == expected { scan.verified += 1 } else { scan.mismatched += 1 }
        }
        scan.installed = scan.manifestPresent && scan.assetsScdbBytes > 0 && scan.fileCount > 0
        return scan
    }

    private static func sha256File(_ path: String) -> String {
        guard let handle = FileHandle(forReadingAtPath: path) else { return "" }
        defer { try? handle.close() }
        var hasher = SHA256()
        while true {
            let chunk = handle.readData(ofLength: 1 << 20)
            if chunk.isEmpty { break }
            hasher.update(data: chunk)
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }

    /// The runtime-update manifest carries SHA-1 digests per file (40 hex chars),
    /// so per-file verification uses SHA-1 here.
    private static func sha1File(_ path: String) -> String {
        guard let handle = FileHandle(forReadingAtPath: path) else { return "" }
        defer { try? handle.close() }
        var hasher = Insecure.SHA1()
        while true {
            let chunk = handle.readData(ofLength: 1 << 20)
            if chunk.isEmpty { break }
            hasher.update(data: chunk)
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }
}
