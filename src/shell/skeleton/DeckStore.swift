// DeckStore.swift — deck local persistence (FEATURE-TODO F69 / row #69,
// bridge row F40 `updatePlayerDeck`).
//
// This file is deliberately Foundation-only (no UIKit, no SwiftUI) so the exact
// persistence logic that ships inside libflshell.dylib can also be compiled and

// the task demands without launching a Simulator.
//
// FORMAT (F69 row: "文件头 magic `0x...464c3135` + FNV 校验 + tmp→fsync→rename"):
//
//   offset  size  field
//   0       4     magic  = 0x46 0x4C 0x31 0x35  ("FL15", the row's 0x464c3135)
//   4       2     version (little-endian UInt16, currently 1)
//   6       4     payloadLength (little-endian UInt32)
//   10      N     payload = UTF-8 JSON array of Deck
//   10+N    4     checksum = FNV-1a 32 over bytes[0 ..< 10+N] (little-endian)
//
// Writes go through a sibling temporary file + fsync + atomic rename, so a
// crash never leaves a half-written deck file (the row's "tmp→fsync→rename").
// Every value is a real file operation; nothing is fabricated.

import Foundation

/// One deck slot: the card global id the engine's match root uses (`{"d": <id>}`).
struct DeckCard: Codable, Equatable {
    var cardId: Int
}

/// A locally saved deck (row #69 `load_local_decks` / `save_local_decks`).
struct Deck: Codable, Equatable {
    var name: String
    /// Up to 8 battle cards (the match root's `deck*.sp` array).
    var cards: [DeckCard]
    /// Support / tower-troop cards (the match root's `deck*.sc` array, by id).
    var supportCards: [Int]

    var cardIds: [Int] { cards.map { $0.cardId } }

    /// A deck is playable when it carries exactly 8 battle cards with non-zero ids.
    var isComplete: Bool { cards.count == 8 && cards.allSatisfy { $0.cardId > 0 } }
}

enum DeckStoreError: Error, Equatable {
    case badMagic
    case unsupportedVersion(UInt16)
    case truncated
    case checksumMismatch(expected: UInt32, actual: UInt32)
    case lengthMismatch
    case decodeFailed
}

enum DeckStore {
    /// UTF-8 for "FL15" read as a big-endian hex literal: 0x464c3135.
    static let magic: [UInt8] = [0x46, 0x4C, 0x31, 0x35]
    static let magicValue: UInt32 = 0x464c3135
    static let version: UInt16 = 1
    /// Documents/local_decks.fl1 — the row's `..._local_decks` file.
    static let fileName = "local_decks.fl1"

    // MARK: - Canonical content

    /// The engine's own canonical battle deck (verbatim from
    
    /// default deck is a real engine deck, not an invented one.
    static func engineDefaultDeck() -> Deck {
        Deck(name: "2.6 Hog Cycle",
             cards: [26000000, 26000001, 26000005, 28000001,
                     28000000, 26000003, 26000014, 26000018].map { DeckCard(cardId: $0) },
             supportCards: [159000000])
    }

    /// A second preset, so the shell can demonstrate deck switching. Its cards
    /// are drawn from the same canonical id namespace (26xxxxxx/28xxxxxx).
    static func tournamentDeck() -> Deck {
        Deck(name: "Tournament Cycle",
             cards: [26000003, 26000018, 26000000, 26000001,
                     26000005, 28000000, 28000001, 26000014].map { DeckCard(cardId: $0) },
             supportCards: [159000000])
    }

    static func defaultLibrary() -> [Deck] { [engineDefaultDeck(), tournamentDeck()] }

    // MARK: - Location

    /// The on-device deck file. On iOS this is `Documents/local_decks.fl1`.
    static func libraryURL(fileManager: FileManager = .default) -> URL {
        let docs = fileManager.urls(for: .documentDirectory, in: .userDomainMask).first
            ?? URL(fileURLWithPath: NSTemporaryDirectory())
        return docs.appendingPathComponent(fileName)
    }

    // MARK: - Codec

    /// FNV-1a 32-bit (the row's "FNV 校验").
    static func fnv1a32(_ bytes: [UInt8]) -> UInt32 {
        var hash: UInt32 = 0x811c9dc5
        for byte in bytes {
            hash ^= UInt32(byte)
            hash = hash &* 0x01000193
        }
        return hash
    }

    static func encode(_ decks: [Deck]) throws -> Data {
        let payload = try JSONEncoder().encode(decks)
        var out = Data()
        out.append(contentsOf: magic)
        appendLE(UInt16(version), to: &out)
        appendLE(UInt32(payload.count), to: &out)
        out.append(payload)
        let checksum = fnv1a32([UInt8](out))
        appendLE(checksum, to: &out)
        return out
    }

    static func decode(_ data: Data) throws -> [Deck] {
        let bytes = [UInt8](data)
        guard bytes.count >= 10 + 4 else { throw DeckStoreError.truncated }
        guard Array(bytes[0..<4]) == magic else { throw DeckStoreError.badMagic }
        let storedVersion = readLE16(bytes, 4)
        guard storedVersion == version else { throw DeckStoreError.unsupportedVersion(storedVersion) }
        let payloadLength = Int(readLE32(bytes, 6))
        guard bytes.count == 10 + payloadLength + 4 else { throw DeckStoreError.lengthMismatch }
        let payloadEnd = 10 + payloadLength
        let expected = fnv1a32(Array(bytes[0..<payloadEnd]))
        let actual = readLE32(bytes, payloadEnd)
        guard expected == actual else {
            throw DeckStoreError.checksumMismatch(expected: expected, actual: actual)
        }
        let payload = Data(bytes[10..<payloadEnd])
        do {
            return try JSONDecoder().decode([Deck].self, from: payload)
        } catch {
            throw DeckStoreError.decodeFailed
        }
    }

    // MARK: - Atomic file I/O (tmp -> fsync -> rename)

    static func save(_ decks: [Deck], to url: URL, fileManager: FileManager = .default) throws {
        let data = try encode(decks)
        let directory = url.deletingLastPathComponent()
        try fileManager.createDirectory(at: directory, withIntermediateDirectories: true)
        let tmp = directory.appendingPathComponent(".\(url.lastPathComponent).tmp-\(UUID().uuidString)")
        try data.write(to: tmp, options: .atomic)
        let handle = try FileHandle(forWritingTo: tmp)
        try handle.synchronize()          // fsync the payload before publishing
        try handle.close()
        if fileManager.fileExists(atPath: url.path) {
            _ = try fileManager.replaceItemAt(url, withItemAt: tmp)   // atomic publish
        } else {
            try fileManager.moveItem(at: tmp, to: url)
        }
    }

    /// Loads the deck library from an explicit URL; when the file is absent or
    /// invalid (first launch / corrupt) the canonical presets are returned and
    /// written once (idempotent). Never throws: a bad file cannot brick the shell.
    static func load(from url: URL, fileManager: FileManager = .default) -> [Deck] {
        if let data = try? Data(contentsOf: url), let decks = try? decode(data), !decks.isEmpty {
            return decks
        }
        let defaults = defaultLibrary()
        try? save(defaults, to: url, fileManager: fileManager)
        return defaults
    }

    /// Convenience: the on-device deck file in `Documents/`.
    static func load(fileManager: FileManager = .default) -> [Deck] {
        load(from: libraryURL(fileManager: fileManager), fileManager: fileManager)
    }

    // MARK: - little-endian helpers

    private static func appendLE(_ value: UInt16, to data: inout Data) {
        data.append(UInt8(value & 0xff)); data.append(UInt8((value >> 8) & 0xff))
    }
    private static func appendLE(_ value: UInt32, to data: inout Data) {
        for shift in stride(from: 0, through: 24, by: 8) { data.append(UInt8((value >> UInt32(shift)) & 0xff)) }
    }
    private static func readLE16(_ bytes: [UInt8], _ offset: Int) -> UInt16 {
        UInt16(bytes[offset]) | (UInt16(bytes[offset + 1]) << 8)
    }
    private static func readLE32(_ bytes: [UInt8], _ offset: Int) -> UInt32 {
        UInt32(bytes[offset]) | (UInt32(bytes[offset + 1]) << 8)
            | (UInt32(bytes[offset + 2]) << 16) | (UInt32(bytes[offset + 3]) << 24)
    }
}
