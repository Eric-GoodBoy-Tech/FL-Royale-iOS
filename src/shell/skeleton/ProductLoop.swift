// ProductLoop.swift — the minimal product-face loop: AI-select hand-off (F41),
// deck -> configure path (F40), result + return-to-lobby (F35/F36/F26).
//
// Foundation-only (no UIKit/SwiftUI) so the exact state machine that ships inside
// libflshell.dylib is also exercised by `tests/HostTests.swift` on the host — the
// unit-level proof this pass delivers (no Simulator run).
//
// HONESTY: this file does NOT implement AI inference. It carries the chosen model
// id to the match loop's hand-off point (`MatchRequest.modelId` / the AI bridge
// entry the E2E wave will call). The only engine contact is the `configure`
// request body, assembled verbatim from the frozen canonical match root
// (`probe_match_root_generated.h`) with the selected deck substituted in.

import Foundation
import Darwin

// MARK: - AI model catalog (N8 / F41)

/// One selectable opponent model. Fields are the real onnx-regen provenance:
/// `porting/evidence/onnx-regen/report.md` §3 table.
struct AIModel: Codable, Equatable {
    let id: String
    let displayName: String
    let checkpoint: String
    let modelSha256: String
    /// Bundled artifact the on-device AI bridge loads. It keeps the catalog's
    /// policy id and the shorter artifact suffix distinct (hog26_proactive ->
    /// v4_hog26_1_...), exactly like src/runtime/abi/ai_catalog.json.
    let artifactName: String
}

enum AICatalog {
    static let models: [AIModel] = [
        AIModel(id: "general", displayName: "Moonlight (default)",
                checkpoint: "General/checkpoint-step-00000460.pt",
                modelSha256: "bfa2dfdb690830892d45af65a33ab5e8150231d8ea749b46566b6c3dc0a3ca71",
                artifactName: "v4_general_fullshape_uint8_embedded.onnx"),
        AIModel(id: "active_il", displayName: "Sunlight",
                checkpoint: "active IL/checkpoint-step-00000030.pt",
                modelSha256: "047a7bffade8af9b5414197a9e2af1868e629e9034de227d447cb26a01cd6ea5",
                artifactName: "v4_active_il_fullshape_uint8_embedded.onnx"),
        AIModel(id: "il", displayName: "Firstlight",
                checkpoint: "IL/checkpoint-step-00029396.pt",
                modelSha256: "06873bb43ee174b99db87a7eafe39e4a492170fc250a0c74472bbd588dd28b57",
                artifactName: "v4_il_fullshape_uint8_embedded.onnx"),
        AIModel(id: "hog26_proactive", displayName: "2.6 master 1",
                checkpoint: "2_6hog_expert/hog26-specialist1.pt",
                modelSha256: "81337494345592168ad619c962f0a6f564d13b9236e0f51872126273507f9fe3",
                artifactName: "v4_hog26_1_fullshape_uint8_embedded.onnx"),
        AIModel(id: "hog26_measured", displayName: "2.6 master 2",
                checkpoint: "2_6hog_expert/hog26-specialist2.pt",
                modelSha256: "9571e2d84b33b48cf703848e437e3a2af2bbd3ab1721a4003faf7956a5c7b74a",
                artifactName: "v4_hog26_2_fullshape_uint8_embedded.onnx"),
    ]

    static let defaultModelId = "general"

    static func model(id: String) -> AIModel? { models.first { $0.id == id } }
    static func contains(id: String) -> Bool { model(id: id) != nil }

    /// Availability check (N8 "可用性校验"): the model is usable when its bundled
    /// artifact is present. This pass ships no model payload, so the check
    /// honestly reports what the bundle contains — it does not assume ready.
    static func isAvailable(_ model: AIModel, bundleURL: URL?) -> Bool {
        guard let bundleURL else { return false }
        // The picker host loads <exe-dir>/firstlight/<artifact>, so the
        // readiness display must read that same location.
        let url = bundleURL.appendingPathComponent("firstlight").appendingPathComponent(model.artifactName)
        return FileManager.default.fileExists(atPath: url.path)
    }
}

// MARK: - Match root (deck -> configure path, F40)

enum MatchRootError: Error, Equatable { case canonicalCorrupt, deckIncomplete }

enum MatchRootBuilder {
    /// The frozen canonical match root, verbatim from
    /// `porting/probe-ios/src/probe_match_root_generated.h` (sha256 below).
    static let canonicalJSON =
        "{\"battle\":{\"gmt\":1,\"plt\":1,\"t1s\":0,\"t2s\":0,\"gamemode\":72000006,\"hm\":false,\"lvlcap\":0,\"cardlvlmin\":0,\"stp\":0,\"trail\":170000000,\"te\":-1,\"tps\":1,\"deck0\":{\"hdr\":\"BD01\",\"sp\":[{\"d\":26000000},{\"d\":26000001},{\"d\":26000005},{\"d\":28000001},{\"d\":28000000},{\"d\":26000003},{\"d\":26000014},{\"d\":26000018}],\"sc\":[{\"d\":159000000,\"l\":1,\"t\":0,\"c\":1}]},\"deck1\":{\"hdr\":\"BD01\",\"sp\":[{\"d\":26000000},{\"d\":26000001},{\"d\":26000005},{\"d\":28000001},{\"d\":28000000},{\"d\":26000003},{\"d\":26000014},{\"d\":26000018}],\"sc\":[{\"d\":159000000,\"l\":1,\"t\":0,\"c\":1}]},\"avatar0\":{\"accountID.lo\":1,\"accountID.hi\":0,\"expLevel\":1,\"name\":\"Native-0\",\"arena\":54000001,\"welo\":-1,\"scr\":0,\"lti\":0,\"npc\":false},\"avatar1\":{\"accountID.lo\":2,\"accountID.hi\":0,\"expLevel\":1,\"name\":\"Native-1\",\"arena\":54000001,\"welo\":-1,\"scr\":0,\"lti\":0,\"npc\":false},\"location\":15000199,\"arena\":54000001,\"hbd\":[{\"em\":{\"ce\":[],\"de\":[]},\"sk\":{\"os\":[],\"ss\":[],\"rnd\":false},\"bn\":{\"bg\":0,\"fg\":0},\"kt\":1},{\"em\":{\"ce\":[],\"de\":[]},\"sk\":{\"os\":[],\"ss\":[],\"rnd\":false},\"bn\":{\"bg\":0,\"fg\":0},\"kt\":1}]},\"endTick\":7200,\"cmd\":[],\"evt\":[],\"rndSeed\":1,\"time\":-1}"

    /// sha256 of `canonicalJSON` per the generated header; the unit test asserts it.
    static let canonicalSha256 = "1375ef54dda5470cb2158bbb4a4f4e8ec9be2ddf19314407707950193d26755b"

    /// Builds a `configure` body from the canonical root with the selected deck
    /// substituted into `battle.deck0.sp` (and `deck1.sp` when `mirrorToAI`,
    /// the F38 "use current deck for all AI" semantics).
    static func body(for deck: Deck, mirrorToAI: Bool = true) throws -> String {
        guard deck.isComplete else { throw MatchRootError.deckIncomplete }
        guard let data = canonicalJSON.data(using: .utf8),
              var root = try JSONSerialization.jsonObject(with: data) as? [String: Any],
              var battle = root["battle"] as? [String: Any] else {
            throw MatchRootError.canonicalCorrupt
        }
        let slots: [[String: Any]] = deck.cards.map { ["d": $0.cardId] }
        var deck0 = battle["deck0"] as? [String: Any] ?? [:]
        deck0["sp"] = slots
        battle["deck0"] = deck0
        if mirrorToAI {
            var deck1 = battle["deck1"] as? [String: Any] ?? [:]
            deck1["sp"] = slots
            battle["deck1"] = deck1
        }
        root["battle"] = battle
        let out = try JSONSerialization.data(withJSONObject: root, options: [.sortedKeys])
        return String(data: out, encoding: .utf8) ?? ""
    }

    /// The full control line the shell sends over cr-native-control.v1.
    static func configureRequest(for deck: Deck, mirrorToAI: Bool = true) throws -> String {
        "configure " + (try body(for: deck, mirrorToAI: mirrorToAI))
    }
}

// MARK: - Native battle handoff (run off the UIKit main thread)

/// The production hand-off: the picker accept edge (request id + model
/// preload + nativeOnBattleReady), and the commit the frame pump publishes
/// when it starts the battle. The shell sends no fixture and no configure
/// body: prepareMatch builds the fixture from the engine deck. It also holds
/// no start deadline and invents no retry: the original finishReady clears
/// its request immediately after nativeOnBattleReady. No visible-play path
/// and no sample gate: the shell never drives the scene and never treats the
/// CU-000238 observer as a producer or success signal.
enum NativeBattleHandoff {
    struct Record { let command: String; let response: String }
    struct Ownership: Equatable { let manager: Int64; let world: Int64; let screen: Int64 }
    struct Result { let ready: Bool; let owner: Ownership?; let configured: Bool; let error: String?; let records: [Record] }

    static func object(_ response: String) -> [String: Any]? {
        guard let data = response.data(using: .utf8) else { return nil }
        return (try? JSONSerialization.jsonObject(with: data)) as? [String: Any]
    }
    static func isOK(_ response: String) -> Bool { object(response)?["ok"] as? Bool == true }

    /// CU-000226 parent input: the runner identity pins the host boot binds
    /// before the first frame (flai_boot.m:637 ->
    /// FLHostSessionBindRunnerPins). Forwarding to that same host entry keeps
    /// one pin store and one admission predicate; an absent host symbol is a
    /// no-op, never a fabricated pin.
    static func bindRunnerPins() {
        guard let symbol = dlsym(UnsafeMutableRawPointer(bitPattern: -2), "FLHostSessionBindRunnerPins") else { return }
        typealias BindPins = @convention(c) (UnsafePointer<CChar>) -> Int32
        let bind = unsafeBitCast(symbol, to: BindPins.self)
        Bundle.main.bundleURL.path.withCString { _ = bind($0) }
    }

    /// The original `BattlePickerRouter.requestFromNative` answer. The two
    /// non-owned answers stay distinct because the product consequence differs:
    /// 0 means this click is not the picker's — no request exists, the lobby
    /// stays usable and the same path may be used again; -1 means the
    /// host/probe image is unavailable, so nothing could own the start.
    enum StartAnswer: Equatable { case owned, notOwned, unavailable }

    struct StartStatus {
        let answer: StartAnswer
        /// The failure text. Nil whenever the click produced no failure: an
        /// unowned click is not a terminal, so no terminal text is invented.
        let error: String?
        let records: [Record]
        var accepted: Bool { answer == .owned }
    }

    /// The original accept edge, run by the product face that already owns the
    /// AI selection: Android BattlePickerRouter.requestFromNative -> model
    /// preload -> nativeOnBattleReady. The request id comes from the bridge and
    /// the host preloads/commits the model identity; no fixture is sent here,
    /// so prepareMatch builds it from the engine deck exactly as the Android
    /// picker's finishReady path. `call` returns 1 (a request owns the start;
    /// a duplicate click while a dialog/load is active is covered by the first
    /// request), 0 (this click is not the picker's) or -1 (host/probe image
    /// unavailable).
    static func start(aiId: String, call: (String) -> Int32) -> StartStatus {
        let status = call(aiId)
        let records = [Record(command: "battle-picker-select \(aiId)",
                              response: "status=\(status)")]
        switch status {
        case 1:
            return StartStatus(answer: .owned, error: nil, records: records)
        case 0:
            // requestFromNative -> false: the click did not open the picker.
            // It is neither a start nor a cancel, so nothing terminal is
            // recorded and the product goes back to the usable lobby.
            return StartStatus(answer: .notOwned, error: nil, records: records)
        default:
            return StartStatus(answer: .unavailable,
                              error: "the native picker is unavailable for \(aiId)",
                              records: records)
        }
    }

    /// Takes the identity the original onNativeBattleCreated commit announced
    /// (local_app_scene.inc:240-243). The host callback is the arrival edge; the
    /// probe read is that commit's projection. Nothing here waits or drives.
    static func commit(generation: Int64, call: (String) -> String) -> Result {
        let command = "local-scene-await \(generation)"
        let response = call(command)
        let records = [Record(command: command, response: response)]
        guard let started = object(response), started["ok"] as? Bool == true,
              started["running"] as? Bool == true,
              let controller = number(started, "controller"), controller > 0,
              let manager = number(started, "manager"), manager > 0,
              let world = number(started, "world"), world > 0 else {
            return Result(ready: false, owner: nil, configured: true,
                          error: "native battle not committed: " + awaitDetail(object(response)),
                          records: records)
        }
        return Result(ready: true, owner: Ownership(manager: manager, world: world, screen: controller),
                      configured: true, error: nil, records: records)
    }

    private static func number(_ value: [String: Any], _ key: String) -> Int64? {
        (value[key] as? NSNumber)?.int64Value
    }

    /// Structured reason from the probe's commit reply (admission and boot
    /// facts, never a fabricated owner).
    private static func awaitDetail(_ started: [String: Any]?) -> String {
        guard let started else { return "the commit reply returned no object" }
        var parts: [String] = []
        if let reason = started["reason"] as? String, !reason.isEmpty { parts.append(reason) }
        if started["homeRequested"] as? Bool == true { parts.append("homeRequested") }
        if let admitted = started["admitted"] as? Bool { parts.append("admitted=\(admitted)") }
        if let pins = started["pinsBound"] as? Bool { parts.append("pinsBound=\(pins)") }
        if let resources = started["resourcesVerified"] as? Bool { parts.append("resourcesVerified=\(resources)") }
        if let boot = started["bootReady"] as? Bool { parts.append("bootReady=\(boot)") }
        return parts.isEmpty ? "incomplete scene owner" : parts.joined(separator: "; ")
    }

    /// Read-only revalidation of an already-started scene. `cold-scene-sample`
    /// is CU-000238's observer; it never starts or replaces a scene here.
    static func resume(owner: Ownership, call: (String) -> String) -> Result {
        var records: [Record] = []
        let response = call("cold-scene-sample 1")
        records.append(Record(command: "cold-scene-sample 1", response: response))
        guard isOK(response), let sample = object(response),
              (sample["controller"] as? NSNumber)?.int64Value == owner.screen,
              (sample["manager"] as? NSNumber)?.int64Value == owner.manager,
              (sample["world"] as? NSNumber)?.int64Value == owner.world,
              (sample["subtype58"] as? NSNumber)?.int64Value == 1,
              sample["worldReadable"] as? Bool == true else {
            return Result(ready: false, owner: nil, configured: true,
                          error: "retained native scene changed; no new match created", records: records)
        }
        return Result(ready: true, owner: owner, configured: true, error: nil, records: records)
    }
}

// MARK: - Product loop state machine

enum LobbyPage: String, Equatable {
    case lobby, deckBuilder, aiSelect, match, result
}

/// F35 shows win / loss / draw / deck-incomplete / cannot-continue.
enum MatchOutcome: String, Equatable {
    case win, loss, draw, deckIncomplete, cannotContinue
}

/// The hand-off record: everything the match loop (and, later, the AI bridge)
/// needs. `modelId` is the AI-select id carried into the match (F41).
struct MatchRequest: Equatable {
    let configureBody: String
    let modelId: String
    let modelDisplayName: String
    let deckName: String

    /// The AI bridge entry the E2E wave will call (nativeOnBattleReady analogue).
    var battleReadyCommand: String { "ai-battle-ready:\(modelId)" }
}

struct ShellLoop {
    var decks: [Deck]
    var selectedDeckIndex: Int = 0
    var selectedAIModelId: String = AICatalog.defaultModelId
    var page: LobbyPage = .lobby
    var lastRequest: MatchRequest?
    var lastOutcome: MatchOutcome?
    /// The model id pinned for the in-flight match (carried past start).
    private(set) var pendingAIModelId: String?

    init(decks: [Deck] = DeckStore.load()) {
        self.decks = decks.isEmpty ? DeckStore.defaultLibrary() : decks
    }

    var selectedDeck: Deck {
        decks.indices.contains(selectedDeckIndex) ? decks[selectedDeckIndex] : decks[0]
    }

    // MARK: deck (F69 / F40)
    @discardableResult
    mutating func selectDeck(index: Int) -> Bool {
        guard decks.indices.contains(index) else { return false }
        selectedDeckIndex = index
        return true
    }

    @discardableResult
    mutating func selectDeck(named name: String) -> Bool {
        guard let index = decks.firstIndex(where: { $0.name == name }) else { return false }
        selectedDeckIndex = index
        return true
    }

    /// F40 `updatePlayerDeck`: persists the current library and exposes the
    /// selected deck through the loop (the match configure path reads it).
    func persistDecks() throws {
        try DeckStore.save(decks, to: DeckStore.libraryURL())
    }

    // MARK: AI select (F41)
    @discardableResult
    mutating func selectAIModel(_ id: String) -> Bool {
        guard AICatalog.contains(id: id) else { return false }
        selectedAIModelId = id
        return true
    }

    /// Assembles the match request; nil when the selected deck is incomplete.
    func buildMatchRequest() -> MatchRequest? {
        guard let body = try? MatchRootBuilder.body(for: selectedDeck) else { return nil }
        let model = AICatalog.model(id: selectedAIModelId) ?? AICatalog.models[0]
        return MatchRequest(configureBody: body, modelId: model.id,
                            modelDisplayName: model.displayName, deckName: selectedDeck.name)
    }

    /// Starts the match and carries the selected model id into the loop (F41).
    @discardableResult
    mutating func startMatch() -> MatchRequest? {
        guard let request = buildMatchRequest() else {
            lastOutcome = .deckIncomplete
            page = .result
            return nil
        }
        pendingAIModelId = request.modelId
        lastRequest = request
        page = .match
        return request
    }

    // MARK: result + return to lobby (F35/F36/F26)
    mutating func finishMatch(_ outcome: MatchOutcome) {
        lastOutcome = outcome
        page = .result
    }

    /// The F26 read_battle_result -> showResult seam. This pass has no engine
    /// battle-result read (depends on G-02), so it takes the value the caller
    /// already holds; it fabricates nothing.
    mutating func finishMatch(reportedOutcome: MatchOutcome) {
        finishMatch(reportedOutcome)
    }

    /// Shell-only suspension: the native match and its selected AI/request
    /// remain owned. This is not an engine exit or a result.
    mutating func retainMatchInLobby() { page = .lobby }

    /// The Battle click never opened a picker request (requestFromNative ->
    /// false). No pending request exists, so the optimistic hand-off the
    /// surface assembled for presentation is dropped and the lobby - still
    /// holding its deck storage - is ready for the same path again.
    mutating func discardUnstartedMatch() {
        page = .lobby
        lastRequest = nil
        pendingAIModelId = nil
    }

    /// Legacy result-only path. Never use it for an active native match.
    mutating func returnToLobby() {
        page = .lobby
        lastRequest = nil
    }

    // MARK: navigation
    mutating func openDeckBuilder() { page = .deckBuilder }
    mutating func openAISelect() { page = .aiSelect }
}
