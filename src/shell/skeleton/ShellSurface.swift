// The local product keeps the client window as the owner of Home and battle.
// Its host surface presents the platform dialogs and notices. The diagnostic
// workbench is an independent full-window surface with the probe console.

import SwiftUI
import UIKit
import Foundation

private let kProbeBufferBytes = 131_072
private let kDefaultPort: Int32 = 26789

// MARK: - Probe client (cr-native-control.v1)

struct ProbeEntry: Identifiable {
    let id = UUID()
    let verb: String
    let request: String
    let response: String
    let ok: Bool
}

private func probeRequest(port: Int32, _ request: String) -> String {
    let buffer = UnsafeMutablePointer<CChar>.allocate(capacity: kProbeBufferBytes)
    defer { buffer.deallocate() }
    buffer.initialize(repeating: 0, count: kProbeBufferBytes)
    _ = request.withCString { req in
        flshell_probe_call(port, req, buffer, Int32(kProbeBufferBytes))
    }
    return String(cString: buffer)
}

private func readProductScene(_ request: String) -> String {
    var response = [CChar](repeating: 0, count: 4096)
    return response.withUnsafeMutableBufferPointer { buffer in
        request.withCString {
            _ = flshell_read_product_scene($0, buffer.baseAddress, Int32(buffer.count))
        }
        return String(cString: buffer.baseAddress!)
    }
}

private func responseIsOk(_ s: String) -> Bool {
    NativeBattleHandoff.isOK(s)
}

private func jsonScalar(_ s: String, _ key: String) -> String? {
    guard let r = s.range(of: "\"\(key)\":") else { return nil }
    let rest = s[r.upperBound...]
    let trimmed = rest.drop { $0 == " " || $0 == "\"" }
    let value = trimmed.prefix { $0 != "," && $0 != "}" && $0 != "\"" }
    let out = String(value)
    return out.isEmpty ? nil : out
}

// MARK: - Model

final class ShellModel: ObservableObject {
    @Published var port: Int32 = kDefaultPort
    @Published var protocolVersion = "?"
    @Published var engineAttached = false
    @Published var bootstrappedOK = false
    @Published var entries: [ProbeEntry] = []
    @Published var engineVerbSummary = "no engine verb yet"
    @Published var engineVerbOK = false
    @Published var resources: ResourceStatus?
    @Published var nickname = "Firstlight CR"
    @Published var offlineNotice = true
    @Published var showExitConfirm = false
    @Published var installedAt = Date()
    @Published var deckNotice: String?
    @Published var battlePreparing = false
    @Published var nativeBattleVisible = false
    @Published private(set) var retainedBattle: NativeBattleHandoff.Ownership?
    @Published private(set) var matchStateUncertain = false
    // B15 host adapter state: the result/leave dialogs and the local profile
    // are owned by lib_flai_host (LocalBattleRuntime's analogue). The shell
    // only displays the ordered events and invokes the positive/negative action.
    @Published private(set) var resultGeneration: Int64 = 0
    // The original dialog text (LocalBattleRuntime.java:150-157), copied from
    // the host when it accepts the display at java:146-148.
    @Published private(set) var resultTitle = ""
    @Published private(set) var resultMessage = ""
    @Published private(set) var resultAction = ""
    @Published var renamePrompt = false
    @Published var renameDraft = ""
    @Published var renameError: String?
    @Published var hostNotice: String?
    private let usesNativeHome: Bool
    private var pendingHostNotices: [String] = []
    private weak var nativeRenameController: UIViewController?
    private let battleQueue = DispatchQueue(label: "flshell.native-battle")
    private var pendingBattlePresentationGeneration: Int64?

    /// The minimal product loop (F69/F41/F35/F36/F40).
    @Published var loop: ShellLoop

    private var hostEventTimer: Timer?
    private var booted = false

    init(usesNativeHome: Bool = false) {
        self.usesNativeHome = usesNativeHome
        loop = usesNativeHome ? ShellLoop(decks: DeckStore.defaultLibrary()) : ShellLoop()
    }

    var presentsPlatformDialog: Bool {
        loop.page == .result || showExitConfirm
    }

    // MARK: lifecycle

    func boot() {
        guard !booted else { return }
        booted = true
        if let env = ProcessInfo.processInfo.environment["CRPROBE_IOS_PORT"],
           let p = Int32(env), p > 0, p < 65536 {
            port = p
        }
        resources = ResourceBootstrap.inspectAndMark()
        NativeBattleHandoff.bindRunnerPins()
        if flshell_diagnostic_port() == port {
            _ = issue("ping", "ping")
            _ = issue("attest", "attest")
        } else {
            writeTranscript()
        }
        beginHostEvents()
    }

    // MARK: probe

    func issue(_ verb: String, _ request: String) -> String {
        // Even diagnostic buttons must not synchronously wait on the probe's
        // control lane while its background scene call is waiting for UIKit.
        guard !battlePreparing else {
            let response = "{\"ok\":false,\"error\":\"shell-handoff-busy\"}"
            record(verb, request, response)
            return response
        }
        if (retainedBattle != nil || matchStateUncertain) && request == "configure" {
            let response = "{\"ok\":false,\"error\":\"native-match-retained\"}"
            record(verb, request, response)
            return response
        }
        let response = probeRequest(port: port, request)
        record(verb, request, response)
        return response
    }

    private func record(_ verb: String, _ request: String, _ response: String) {
        let entry = ProbeEntry(verb: verb, request: request,
                               response: response, ok: responseIsOk(response))
        entries.insert(entry, at: 0)
        if verb == "ping" {
            protocolVersion = jsonScalar(response, "protocol_version") ?? protocolVersion
            if let ea = jsonScalar(response, "engineAttached") {
                engineAttached = (ea == "true")
            }
            bootstrappedOK = jsonScalar(response, "ok") == "true"
        }
        writeTranscript()
    }

    // The former boot-time `configure` warm-up is intentionally gone: the
    // product start now goes through the frame pump's fixture/commit path,
    // and any successful headless `configure` publishes a valid engine match,
    // which makes the original admission predicate
    // (cold_clone::isolated -> cold_worker_running) refuse the boot Home.
    // The probe console keeps `configure` for manual diagnostics only.

    // MARK: host events (B15: result/leave/notice/rename adapters)

    private func beginHostEvents() {
        hostEventTimer = Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in
            self?.pumpHostEvents()
        }
    }

    /// Drain the host's ordered events. The host owns the generation guards and
    /// the profile/AI-deck stores; this method only maps one event to the
    /// product surface (the Android Activity UI thread's dialog/Toast work).
    func pumpHostEvents() {
        guard Thread.isMainThread else { return }
        var text = [CChar](repeating: 0, count: 512)
        while true {
            var kind: Int32 = 0
            var generation: Int64 = 0
            var code: Int32 = 0
            let took = text.withUnsafeMutableBufferPointer { buffer in
                flshell_host_take_event(&kind, &generation, &code, buffer.baseAddress, Int32(buffer.count))
            }
            if took == 0 { break }
            let message = text.withUnsafeBufferPointer { buffer in
                String(cString: buffer.baseAddress!)
            }
            handleHostEvent(kind: Int(kind), generation: generation, code: Int(code),
                            text: message)
        }
    }

    private func postHostNotice(_ text: String) {
        guard usesNativeHome else {
            hostNotice = text
            return
        }
        guard !text.isEmpty else { return }
        pendingHostNotices.append(text)
        if hostNotice == nil { showNextHostNotice() }
    }

    private func showNextHostNotice() {
        guard !pendingHostNotices.isEmpty else {
            hostNotice = nil
            return
        }
        hostNotice = pendingHostNotices.removeFirst()
        Timer.scheduledTimer(withTimeInterval: 2, repeats: false) { [weak self] _ in
            self?.showNextHostNotice()
        }
    }

    private func handleHostEvent(kind: Int, generation: Int64, code: Int, text: String) {
        switch kind {
        case 1: // offline notice (showOfflineFeatureNotice)
            offlineNotice = true
            postHostNotice(text)
        case 2: // rename request (showRenamePlayer)
            // Recheck at presentation, after the asynchronous host handoff.
            guard !renamePrompt else { return }
            var activeGeneration: Int64 = 0
            if flshell_host_active_generation(&activeGeneration) == 0 && activeGeneration != 0 { return }
            renameDraft = text.isEmpty ? nickname : text
            renameError = nil
            renamePrompt = true
            if usesNativeHome { presentNativeRename() }
        case 3: // result (showResult)
            // java:146-148 runs here, when the product surface displays it: the
            // host re-checks the generation/abandoned state and resultDialog.isShowing()
            // and returns the original dialog text only when it should show.
            var title = [CChar](repeating: 0, count: 128)
            var message = [CChar](repeating: 0, count: 256)
            var action = [CChar](repeating: 0, count: 32)
            let allowed = title.withUnsafeMutableBufferPointer { titleBuffer in
                message.withUnsafeMutableBufferPointer { messageBuffer in
                    action.withUnsafeMutableBufferPointer { actionBuffer in
                        flshell_host_present_result(generation, Int32(code),
                                                    titleBuffer.baseAddress, Int32(titleBuffer.count),
                                                    messageBuffer.baseAddress, Int32(messageBuffer.count),
                                                    actionBuffer.baseAddress, Int32(actionBuffer.count))
                    }
                }
            }
            guard allowed == 1 else { return }
            pendingBattlePresentationGeneration = nil
            resultGeneration = generation
            resultTitle = String(cString: title)
            resultMessage = String(cString: message)
            resultAction = String(cString: action)
            showExitConfirm = false
            battlePreparing = false
            retainedBattle = nil
            matchStateUncertain = false
            if nativeBattleVisible { restoreShellOverlay(); nativeBattleVisible = false }
            loop.finishMatch(outcome(forResultCode: code))
            writeTranscript()
        case 4: // Toast-equivalent notice (AI deck save result)
            postHostNotice(text)
            deckNotice = text
        case 5: // the original onNativeBattleCreated arrival
            // The frame pump committed the battle on its own thread; this event
            // is that callback. The scene exists, so the surface takes the same
            // identity from the session commit instead of hiding it behind the
            // overlay (a submit whose transport answer was lost still starts).
            resolveCommittedBattle(generation: generation)
        case 6: // the failed start's Home request (local_app_scene.inc:244)
            // The original product returns to Home: no owner, no dialog, and a
            // later attempt is allowed once Home is back. Nothing is cancelled.
            guard battlePreparing else { return }
            pendingBattlePresentationGeneration = nil
            battlePreparing = false
            matchStateUncertain = false
            engineVerbOK = false
            loop.retainMatchInLobby()
            engineVerbSummary = "Battle start abandoned; the pump returned Home"
            writeTranscript()
        case 7: // the picker request ended without a ready (preload/cancel)
            // Android's picker closes on a failed/timed-out model load and the
            // surface stays Home; no scene was prepared. Nothing is retried.
            // The terminal carries no key, so it ends only the attempt that
            // set this latch: startMatch() sets battlePreparing before the
            // request, the host drains terminals in order, and each producer
            // (picker cancel, Home forget, failed start, dropped fixture)
            // emits at most one terminal per attempt, so none survives into a
            // newer one. A terminal drained while no attempt is preparing is
            // consumed and ignored.
            guard battlePreparing else { return }
            pendingBattlePresentationGeneration = nil
            battlePreparing = false
            matchStateUncertain = false
            engineVerbOK = false
            loop.retainMatchInLobby()
            engineVerbSummary = "Battle start cancelled before a native scene was prepared"
            writeTranscript()
        case 8: // the submitted fixture was dropped before a start (local_app_scene.inc:222-224)
            // The original logs the invalid fixture and stays in Home with the
            // deck storage still bound, so Battle can start again. It does not
            // ask for Home; end only this attempt and stay Home.
            guard battlePreparing else { return }
            pendingBattlePresentationGeneration = nil
            battlePreparing = false
            matchStateUncertain = false
            engineVerbOK = false
            loop.retainMatchInLobby()
            engineVerbSummary = "Battle start dropped; the fixture did not validate. Home is ready"
            writeTranscript()
        default:
            break
        }
    }

    private func outcome(forResultCode code: Int) -> MatchOutcome {
        switch code {
        case 0: return .win       // winner 0 -> 胜利
        case 1: return .loss      // winner 1 -> 对局结束
        case -3: return .deckIncomplete
        case -2: return .cannotContinue
        default: return .draw
        }
    }

    private func isCurrentHostBattle(_ generation: Int64) -> Bool {
        var active: Int64 = 0
        return generation > 0 && flshell_host_active_generation(&active) == 0 && active == generation
    }

    /// Reads the identity of the committed battle the host announced. The probe
    /// returns the session state for that generation; the shell takes it as the
    /// owner instead of inventing or waiting for one.
    private func resolveCommittedBattle(generation: Int64) {
        guard loop.page != .result, isCurrentHostBattle(generation) else { return }
        pendingBattlePresentationGeneration = generation
        battleQueue.async { [weak self] in
            let result = NativeBattleHandoff.commit(generation: generation, call: readProductScene)
            DispatchQueue.main.async {
                guard let self, self.pendingBattlePresentationGeneration == generation,
                      self.isCurrentHostBattle(generation) else { return }
                self.pendingBattlePresentationGeneration = nil
                for record in result.records {
                    self.record(record.command.components(separatedBy: " ")[0], record.command, record.response)
                }
                self.battlePreparing = false
                self.engineVerbOK = result.ready
                if let owner = result.owner {
                    self.retainedBattle = owner
                    self.matchStateUncertain = false
                    if self.nativeBattleVisible || showNativeBattle(model: self) {
                        self.nativeBattleVisible = true
                        self.loop.page = .match
                        self.engineVerbSummary = "Native battle ready — AI not started"
                    } else {
                        self.engineVerbSummary = "Native window unavailable; match retained"
                    }
                } else {
                    // The commit happened (the host callback) but the projection
                    // did not identify it; never claim an owner and never allow a
                    // second start against the same live scene.
                    self.retainedBattle = nil
                    self.matchStateUncertain = true
                    if showNativeBattle(model: self) { self.nativeBattleVisible = true }
                    self.engineVerbSummary = "Native battle committed; owner unread. " + (result.error ?? "")
                }
                self.writeTranscript()
            }
        }
    }

    /// Result dialog positive (java:152-154): finish the battle and return Home.
    /// Generation 0 (deck incomplete) owns no native battle, so only dismiss.
    func completeResultAndReturnHome() {
        guard !battlePreparing else { return }
        if resultGeneration != 0 { _ = flshell_host_finish_generation(resultGeneration) }
        _ = flshell_host_dismiss_result()
        pendingBattlePresentationGeneration = nil
        resultGeneration = 0
        resultTitle = ""
        resultMessage = ""
        resultAction = ""
        retainedBattle = nil
        matchStateUncertain = false
        restoreShellOverlay()
        nativeBattleVisible = false
        loop.returnToLobby()
        engineVerbSummary = "Match finished — returned to Home"
        writeTranscript()
    }

    /// Leave dialog positive (java:166-168): abandon the current generation,
    /// then return Home. A probe-only product falls back to the shell result.
    func leaveMatch() {
        if flshell_host_leave_current() == 0 {
            _ = flshell_host_dismiss_result()
            pendingBattlePresentationGeneration = nil
            battlePreparing = false
            resultGeneration = 0
            resultTitle = ""
            resultMessage = ""
            resultAction = ""
            retainedBattle = nil
            matchStateUncertain = false
            if nativeBattleVisible { restoreShellOverlay(); nativeBattleVisible = false }
            loop.returnToLobby()
            engineVerbSummary = "Left the match — returned to Home"
            writeTranscript()
        } else {
            loop.finishMatch(.cannotContinue)
        }
    }

    private func presentNativeRename() {
        var activeGeneration: Int64 = 0
        if flshell_host_active_generation(&activeGeneration) == 0 && activeGeneration != 0 {
            renamePrompt = false
            return
        }
        guard let window = gOverlayWindow?.windowScene?.keyWindow,
              let root = window.rootViewController else {
            renamePrompt = false
            return
        }

        // Rename and the native AI picker share the stock window's modal stack.
        var presenter = root
        while let presented = presenter.presentedViewController { presenter = presented }
        if (presenter.isBeingPresented || presenter.isBeingDismissed),
           let transition = presenter.transitionCoordinator,
           transition.animate(alongsideTransition: nil, completion: { [weak self] _ in
               self?.presentNativeRename()
           }) {
            return
        }
        guard presenter.viewIfLoaded?.window === window, !presenter.isBeingDismissed else {
            renamePrompt = false
            return
        }

        let controller = UIHostingController(rootView: RenameSheet(model: self))
        controller.modalPresentationStyle = .formSheet
        controller.sizingOptions = .preferredContentSize
        controller.isModalInPresentation = true
        nativeRenameController = controller
        presenter.present(controller, animated: true)
    }

    func dismissRename() {
        renameError = nil
        if let controller = nativeRenameController {
            controller.dismiss(animated: true) { [weak self] in self?.renamePrompt = false }
        } else {
            renamePrompt = false
        }
    }

    func commitRename() {
        let status = renameDraft.withCString { flshell_host_apply_player_name($0) }
        switch status {
        case 0:
            nickname = renameDraft
            dismissRename()
            writeTranscript()
        case -1:
            renameError = "请输入 1–16 个字符的昵称"
        default:
            renameError = "保存失败，请重试"
        }
    }

    // MARK: deck (F69 / F40)

    var decks: [Deck] { loop.decks }
    var selectedDeckIndex: Int { loop.selectedDeckIndex }
    var selectedDeck: Deck { loop.selectedDeck }

    func cardId(at index: Int) -> Int {
        let cards = selectedDeck.cards
        return cards.indices.contains(index) ? cards[index].cardId : 0
    }

    func setCardId(_ id: Int, at index: Int) {
        guard loop.decks.indices.contains(loop.selectedDeckIndex),
              loop.decks[loop.selectedDeckIndex].cards.indices.contains(index) else { return }
        loop.decks[loop.selectedDeckIndex].cards[index].cardId = id
    }

    func selectDeck(index: Int) { _ = loop.selectDeck(index: index) }

    /// F69 save_local_decks + F40 updatePlayerDeck: persist and expose to the
    /// match configure path (the selected deck is read at startMatch()).
    func saveDecks() {
        do {
            try loop.persistDecks()
            let bytes = (try? DeckStore.encode(loop.decks).count) ?? 0
            deckNotice = "saved \(loop.decks.count) decks (\(bytes) B) -> \(DeckStore.fileName)"
        } catch {
            deckNotice = "save failed: \(error)"
        }
        issue("save-local-decks", "ping") // keep a transcript breadcrumb for the E2E wave
    }

    func reloadDecks() {
        loop.decks = DeckStore.load()
        loop.selectDeck(index: min(loop.selectedDeckIndex, max(0, loop.decks.count - 1)))
        deckNotice = "loaded \(loop.decks.count) decks from \(DeckStore.fileName)"
    }

    // MARK: AI select (F41)

    var aiModels: [AIModel] { AICatalog.models }
    var selectedAIModelId: String { loop.selectedAIModelId }
    func selectAI(_ id: String) { _ = loop.selectAIModel(id) }
    func aiDisplayName(_ id: String) -> String { AICatalog.model(id: id)?.displayName ?? id }
    func aiAvailable(_ id: String) -> Bool {
        guard let model = AICatalog.model(id: id) else { return false }
        return AICatalog.isAvailable(model, bundleURL: Bundle.main.bundleURL)
    }

    // MARK: match / result (F35/F36/F26)

    /// Starts the match through the original accept chain: the selected model
    /// id goes to the battle picker (the shell's AI page is its presentation),
    /// the host preloads that policy and writes the ready mailbox, and the
    /// frame pump runs prepareMatch -> nativeSubmitMatch -> start. The shell
    /// sends no fixture and holds no deadline; the started battle (or the
    /// original failure->Home edge) arrives on the host event stream.
    @discardableResult
    func startMatch() -> MatchRequest? {
        guard !battlePreparing, !nativeBattleVisible,
              retainedBattle == nil, !matchStateUncertain else { return nil }
        guard let request = loop.startMatch() else {
            deckNotice = "deck incomplete — cannot start match"
            return nil
        }
        battlePreparing = true
        engineVerbSummary = "Handing the selected AI to the native picker…"
        // requestFromNative, evaluated synchronously on the click: the host
        // entry reads the original click gate and only dispatches the preload
        // (it returns before the model load starts), so UIKit is not blocked.
        // This is the click-time evaluation the original observer gate has;
        // only the surface projection below runs later.
        let submission = NativeBattleHandoff.start(aiId: request.modelId) { ai in
            ai.withCString { flshell_host_request_battle($0) }
        }
        DispatchQueue.main.async { [weak self] in
            guard let self else { return }
            for record in submission.records {
                self.record(record.command.components(separatedBy: " ")[0], record.command, record.response)
            }
            switch submission.answer {
            case .owned:
                // The picker request owns the start now. Its ready is
                // consumed by the frame pump; the outcome arrives on the
                // host event stream (battle_created /
                // battle_start_cancelled / battle_abandoned). The original
                // finishReady cleared its request right after
                // nativeOnBattleReady, so the shell holds no deadline,
                // cancel or retry either.
                self.engineVerbSummary = "Native picker owns the start; waiting for the pump commit"
            case .notOwned:
                // requestFromNative -> false: this click is not the
                // picker's. No request was made, so no terminal exists and
                // none is invented; the lobby stays usable and the same
                // Battle path may be used again.
                self.battlePreparing = false
                self.engineVerbOK = false
                self.loop.discardUnstartedMatch()
                self.engineVerbSummary = "The picker does not own this Battle click; the lobby stays usable"
            case .unavailable:
                // -1 is the distinct host/image failure, not an unowned
                // click: nothing could take the start, so the lobby is
                // restored and a later click retries the same path.
                self.battlePreparing = false
                self.engineVerbOK = false
                self.loop.discardUnstartedMatch()
                self.engineVerbSummary = submission.error ?? "the native picker is unavailable"
            }
            self.writeTranscript()
        }
        return request
    }

    /// The AI bridge hand-off record (nativeOnBattleReady analogue). The AI
    /// inference itself is owned by the AI bridge / E2E wave — not implemented here.
    func battleWithSelectedAI() {
        // The selected model remains in MatchRequest; no inference is claimed.
        startMatch()
    }

    func finishMatch(_ outcome: MatchOutcome) { loop.finishMatch(outcome) }

    /// java:161-165: Back is consumed while the result or leave dialog shows;
    /// the leave dialog only opens with an active generation. A probe-only
    /// product has no host (-1) and keeps the shell's own exit surface.
    func requestExit() {
        if loop.page == .result || showExitConfirm { return }
        var active: Int64 = 0
        if flshell_host_active_generation(&active) == 0 && active == 0 { return }
        showExitConfirm = true
    }

    /// Shell-only return; keeps the SAME manager. No scene-3 request, finish,
    /// or new configure. The button is not a match-exit or a result.
    func returnToLobby() {
        guard !battlePreparing else { return }
        restoreShellOverlay()
        nativeBattleVisible = false
        loop.retainMatchInLobby()
        engineVerbSummary = retainedBattle == nil ? "Shell lobby; native ownership unverified"
            : "Battle retained in process — Resume to show the same match"
        writeTranscript()
    }

    func resumeRetainedBattle() {
        guard !battlePreparing, !nativeBattleVisible, !matchStateUncertain,
              let owner = retainedBattle else { return }
        var active: Int64 = 0
        guard flshell_host_active_generation(&active) == 0, active > 0 else { return }
        let generation = active
        battlePreparing = true
        battleQueue.async { [weak self] in
            let result = NativeBattleHandoff.resume(owner: owner, call: readProductScene)
            DispatchQueue.main.async {
                guard let self, self.retainedBattle == owner,
                      self.isCurrentHostBattle(generation) else { return }
                for record in result.records {
                    self.record("resume", record.command, record.response)
                }
                self.battlePreparing = false
                if result.ready && showNativeBattle(model: self) {
                    self.nativeBattleVisible = true
                    self.loop.page = .match
                    self.engineVerbSummary = "Resumed retained native battle — AI not started"
                } else {
                    self.engineVerbSummary = result.error ?? "Native window unavailable; match retained"
                }
                self.writeTranscript()
            }
        }
    }

    func openDeckBuilder() { loop.openDeckBuilder() }
    func openAISelect() { loop.openAISelect() }
    func openLobby() { loop.page = .lobby }

    // MARK: transcript

    func writeTranscript() {
        guard let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first else { return }
        let loopPayload: [String: Any] = [
            "page": loop.page.rawValue,
            "selectedDeck": loop.selectedDeck.name,
            "deckComplete": loop.selectedDeck.isComplete,
            "deckCount": loop.decks.count,
            "selectedAIModelId": loop.selectedAIModelId,
            "pendingAIModelId": loop.pendingAIModelId ?? "",
            "lastOutcome": loop.lastOutcome?.rawValue ?? "",
            "lastConfigureModelId": loop.lastRequest?.modelId ?? ""
        ]
        let payload: [String: Any] = [
            "protocol": protocolVersion,
            "port": Int(port),
            "bootstrapped": bootstrappedOK,
            "engineAttached": engineAttached,
            "engineVerb": engineVerbSummary,
            "battlePreparing": battlePreparing,
            "nativeBattleVisible": nativeBattleVisible,
            "matchStateUncertain": matchStateUncertain,
            "retainedBattle": retainedBattle.map { ["manager": $0.manager, "world": $0.world, "screen": $0.screen] } ?? [:],
            "loop": loopPayload,
            "entries": entries.map { ["verb": $0.verb, "request": $0.request,
                                     "response": $0.response, "ok": $0.ok] }
        ]
        if let data = try? JSONSerialization.data(withJSONObject: payload,
                                                  options: [.prettyPrinted, .sortedKeys]) {
            try? data.write(to: docs.appendingPathComponent("probe-transcript.json"))
        }
    }
}

// MARK: - Deck slot editor

private struct DeckSlotEditor: View {
    let index: Int
    @ObservedObject var model: ShellModel
    var body: some View {
        let binding = Binding<String>(
            get: { String(model.cardId(at: index)) },
            set: { model.setCardId(Int($0) ?? model.cardId(at: index), at: index) })
        HStack {
            Text("slot \(index + 1)").font(.caption).frame(width: 52, alignment: .leading)
            TextField("card id", text: binding)
                .textFieldStyle(.roundedBorder)
                .keyboardType(.numberPad)
                .font(.system(.caption, design: .monospaced))
        }
    }
}

// MARK: - View

struct ShellSurfaceView: View {
    @ObservedObject var model: ShellModel

    var body: some View {
        NavigationView {
            Group {
                if model.loop.page == .result {
                    resultPage
                } else {
                    ScrollView {
                        VStack(alignment: .leading, spacing: 16) {
                            header
                            navBar
                            offlineBanner
                            resourceSection
                            switch model.loop.page {
                            case .lobby: lobbySection
                            case .deckBuilder: deckBuilderSection
                            case .aiSelect: aiSelectSection
                            case .match: matchSection
                            case .result: EmptyView()
                            }
                            probeSection
                            logSection
                        }
                        .padding()
                    }
                    .navigationTitle("Firstlight CR")
                }
            }
        }
        .navigationViewStyle(.stack)
        .alert("Exit this match?", isPresented: $model.showExitConfirm) {
            Button("Cancel", role: .cancel) {}
            Button("Quit match", role: .destructive) {
                // Android onBackPressed positive: abandon this generation and
                // ask the pump for Home (java:159-171).
                model.leaveMatch()
            }
        } message: { Text("返回大厅后可以选择 AI 并开始新对局。") }
        .sheet(isPresented: $model.renamePrompt) {
            RenameSheet(model: model)
        }
    }

    // MARK: header / nav

    private var header: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("L7 外壳 inside the NR client").font(.headline)
            Text("injected dylib libflshell.dylib — co-resident with libcrprobe_ios.dylib")
                .font(.caption2).foregroundStyle(.secondary)
            HStack(spacing: 12) {
                Label("probe \(model.bootstrappedOK ? "OK" : "?")",
                      systemImage: model.bootstrappedOK ? "checkmark.seal" : "questionmark.diamond")
                Label("engine \(model.engineAttached ? "attached" : "detached")",
                      systemImage: model.engineAttached ? "link" : "link.badge.plus")
            }
            .font(.caption)
            Text("control \(model.protocolVersion) @ 127.0.0.1:\(model.port)").font(.caption2).foregroundStyle(.secondary)
            Text("engine verb: \(model.engineVerbSummary)")
                .font(.system(.caption2, design: .monospaced))
                .foregroundStyle(model.engineVerbOK ? Color.green : Color.orange)
                .lineLimit(2)
            if let latest = model.entries.first {
            if let notice = model.hostNotice {
                Text(notice).font(.caption2).foregroundStyle(.secondary).lineLimit(2)
            }
                Text("last: \(latest.verb) -> \(latest.ok ? "ok:true" : "not-ok")  \(latest.response.prefix(110))")
                    .font(.system(.caption2, design: .monospaced))
                    .foregroundStyle(latest.ok ? Color.green : Color.secondary)
                    .lineLimit(2)
            }
        }
    }

    private var navBar: some View {
        HStack(spacing: 8) {
            Button("Lobby") { model.openLobby() }
            Button("Deck") { model.openDeckBuilder() }
            Button("AI") { model.openAISelect() }
        }
        .buttonStyle(.bordered)
        .font(.caption)
    }

    private var offlineBanner: some View {
        Group {
            if model.offlineNotice {
                HStack {
                    Image(systemName: "wifi.slash")
                    Text("Offline — no servers contacted (row #39 showOfflineFeatureNotice)")
                        .font(.caption)
                    Spacer()
                    Button("Dismiss") { model.offlineNotice = false }.font(.caption)
                }
                .padding(8)
                .background(Color.yellow.opacity(0.2))
                .cornerRadius(8)
            }
        }
    }

    private var resourceSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Runtime resources (rows #45/#46)").font(.title3).bold()
            if let r = model.resources {
                Label("bootstrap \(r.ready ? "READY" : "NOT READY")",
                      systemImage: r.ready ? "shippingbox.fill" : "shippingbox")
                    .font(.caption).foregroundStyle(r.ready ? Color.green : Color.orange)
                Text("runtime update (\(r.runtimeInstalled ? "installed" : "absent")): \(r.runtimeFileCount) files, \(r.runtimeVerified) verified")
                    .font(.system(.caption2, design: .monospaced)).foregroundStyle(.secondary)
            } else {
                Text("(inspect pending)").font(.caption2).foregroundStyle(.secondary)
            }
        }
    }

    // MARK: lobby (D-1 product face)

    private var lobbySection: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Lobby").font(.title3).bold()
            Text("The client's own lobby is suppressed; the shell presents its own (D-1 / report §1.2).")
                .font(.caption).foregroundStyle(.secondary)
            HStack {
                Label(model.selectedDeck.name, systemImage: "square.stack.3d.up")
                    .font(.caption)
                Spacer()
                Label(model.aiDisplayName(model.selectedAIModelId), systemImage: "cpu")
                    .font(.caption)
            }
            .foregroundStyle(.secondary)
            if model.retainedBattle != nil {
                Button { model.resumeRetainedBattle() } label: {
                    Label("Resume retained battle", systemImage: "play.fill").frame(maxWidth: .infinity)
                }
                .buttonStyle(.borderedProminent)
                .accessibilityIdentifier("shell.resume-native-battle")
                .disabled(model.battlePreparing)
            } else if model.matchStateUncertain {
                Text("Native match state uncertain. Restart the app before starting another match.")
                    .foregroundStyle(.orange)
            } else {
                Button { model.startMatch() } label: {
                    Label(model.battlePreparing ? "Preparing native battle…" : "Start native battle (AI not started)", systemImage: "play.fill")
                        .frame(maxWidth: .infinity)
                }
                .buttonStyle(.borderedProminent)
                .accessibilityIdentifier("shell.start-native-battle")
                .disabled(!model.selectedDeck.isComplete || model.battlePreparing)
            }
        }
    }

    // MARK: deck builder (F69 / F40)

    private var deckBuilderSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Deck builder").font(.title3).bold()
            Text("Rows #40/#69 — load/save_local_decks (magic FL15 + FNV + tmp→fsync→rename); this workbench deck is local, while the native match reads the engine Home deck (CU-000259).")
                .font(.caption).foregroundStyle(.secondary)
            Picker("Deck", selection: Binding(get: { model.selectedDeckIndex },
                                             set: { model.selectDeck(index: $0) })) {
                ForEach(Array(model.decks.enumerated()), id: \.offset) { _, deck in
                    Text(deck.name).tag(model.decks.firstIndex(where: { $0.name == deck.name }) ?? 0)
                }
            }
            .pickerStyle(.menu)
            Label(model.selectedDeck.isComplete ? "8 cards — playable" : "incomplete deck",
                  systemImage: model.selectedDeck.isComplete ? "checkmark.circle" : "exclamationmark.triangle")
                .font(.caption)
                .foregroundStyle(model.selectedDeck.isComplete ? Color.green : Color.orange)
            ForEach(0..<model.selectedDeck.cards.count, id: \.self) { i in
                DeckSlotEditor(index: i, model: model)
            }
            HStack {
                Button { model.saveDecks() } label: { Label("Save deck", systemImage: "square.and.arrow.down") }
                    .buttonStyle(.borderedProminent)
                Button { model.reloadDecks() } label: { Label("Reload", systemImage: "arrow.clockwise") }
                    .buttonStyle(.bordered)
            }
            if let notice = model.deckNotice {
                Text(notice).font(.system(.caption2, design: .monospaced)).foregroundStyle(.secondary)
            }
        }
    }

    // MARK: AI select (F41)

    private var aiSelectSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("AI select").font(.title3).bold()
            Text("Row #41 — picker → model id → nativeOnBattleReady hand-off (id carried into the match).")
                .font(.caption).foregroundStyle(.secondary)
            Picker("Model", selection: Binding(get: { model.selectedAIModelId },
                                               set: { model.selectAI($0) })) {
                ForEach(model.aiModels, id: \.id) { Text($0.displayName).tag($0.id) }
            }
            .pickerStyle(.segmented)
            if let m = AIModelCatalogModel(id: model.selectedAIModelId) {
                Text("id=\(m.id) · \(m.checkpoint)").font(.system(.caption2, design: .monospaced))
                    .foregroundStyle(.secondary)
                Label(model.aiAvailable(m.id) ? "artifact present" : "artifact not bundled (E2E wave)",
                      systemImage: model.aiAvailable(m.id) ? "checkmark.seal" : "tray")
                    .font(.caption2).foregroundStyle(model.aiAvailable(m.id) ? Color.green : Color.orange)
            }
            Button { model.battleWithSelectedAI() } label: {
                Label("Start native battle with the selected AI", systemImage: "flag.checkered")
            }
            .buttonStyle(.bordered)
            .disabled(model.battlePreparing)
        }
    }

    // MARK: match

    private var matchSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("In match").font(.title3).bold()
            Text(model.engineVerbSummary)
                .font(.caption).foregroundStyle(.secondary)
            if let request = model.loop.lastRequest {
                Text("model hand-off: \(request.modelId) (\(request.modelDisplayName))")
                    .font(.system(.caption2, design: .monospaced))
                Text("deck: \(request.deckName)").font(.system(.caption2, design: .monospaced))
                Text("deck document \(request.configureBody.count) B (display only; prepareMatch reads the engine deck)")
                    .font(.system(.caption2, design: .monospaced)).foregroundStyle(.secondary)
            }
            Button { model.requestExit() } label: { Label("Exit match (row #36)", systemImage: "arrow.uturn.backward") }
                .buttonStyle(.bordered)
                .disabled(model.battlePreparing)
        }
    }

    // MARK: result sheet (F35/F36/F26)

    private var resultPage: some View {
        VStack(spacing: 20) {
            // java:150-157: the dialog title, message and positive-button label
            // come from the host at the display edge; the shell shows them verbatim.
            Text(model.resultTitle.isEmpty ? "对局结束" : model.resultTitle)
                .font(.title).bold()
            Text(model.resultMessage).font(.body).multilineTextAlignment(.center)
            if let request = model.loop.lastRequest {
                Text("model \(request.modelId) · deck \(request.deckName)")
                    .font(.caption).foregroundStyle(.secondary)
            }
            Button { model.completeResultAndReturnHome() } label: {
                Label(model.resultAction.isEmpty ? "返回大厅" : model.resultAction, systemImage: "house.fill")
                    .frame(maxWidth: .infinity)
            }
            .buttonStyle(.borderedProminent)
            if let latest = model.entries.first {
                Text("engine: \(latest.verb) -> \(latest.ok ? "ok" : "not-ok")  \(latest.response.prefix(90))")
                    .font(.system(.caption2, design: .monospaced)).foregroundStyle(.secondary)
            }
        }
        .padding(32)
    }

    private func resultLabel(_ o: MatchOutcome) -> String {
        switch o {
        case .win: return "Victory"
        case .loss: return "Defeat"
        case .draw: return "Draw"
        case .deckIncomplete: return "Deck incomplete"
        case .cannotContinue: return "Cannot continue"
        }
    }

    private func resultIcon(_ o: MatchOutcome) -> String {
        switch o {
        case .win: return "crown.fill"
        case .loss: return "xmark.circle"
        case .draw: return "equal.circle"
        case .deckIncomplete: return "exclamationmark.triangle"
        case .cannotContinue: return "stop.circle"
        }
    }

    private func resultColor(_ o: MatchOutcome) -> Color {
        switch o {
        case .win: return .green
        case .loss: return .red
        case .draw: return .blue
        case .deckIncomplete, .cannotContinue: return .orange
        }
    }

    // MARK: probe console / log

    private var probeSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Probe verbs (real cr-native-control.v1)").font(.title3).bold()
            HStack {
                probeButton("ping"); probeButton("attest")
                probeButton("configure"); probeButton("observe")
            }
        }
    }

    private func probeButton(_ verb: String) -> some View {
        Button(verb) { _ = model.issue(verb, verb) }.buttonStyle(.bordered)
    }

    private var logSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Transcript").font(.title3).bold()
            if model.entries.isEmpty {
                Text("(no verb issued yet)").font(.caption2).foregroundStyle(.secondary)
            }
            ForEach(model.entries.prefix(10)) { entry in
                VStack(alignment: .leading, spacing: 2) {
                    Text("\(entry.ok ? "OK" : "—")  \(entry.verb)").font(.caption).bold()
                    Text(entry.response).font(.system(.caption2, design: .monospaced))
                        .lineLimit(3).foregroundStyle(.secondary)
                }
                .padding(6)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color.gray.opacity(0.12))
                .cornerRadius(6)
            }
        }
    }
}

/// Tiny lookup used by the AI-select detail line.
private func AIModelCatalogModel(id: String) -> AIModel? { AICatalog.model(id: id) }

/// The rename dialog surface (LocalBattleRuntime.showRenamePlayer:221-262).
/// The host owns validation, persistence, boot-ready and nativeRenamePlayer;
/// this view is the text field and the two buttons.
private struct RenameSheet: View {
    @ObservedObject var model: ShellModel

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("修改昵称").font(.headline)
            Text("昵称会保存在本机，用于大厅和对局。")
                .font(.caption).foregroundStyle(.secondary)
            TextField("1–16 个字符", text: $model.renameDraft)
                .textFieldStyle(.roundedBorder)
            if let error = model.renameError {
                Text(error).font(.caption).foregroundStyle(.red)
            }
            HStack {
                Spacer()
                Button("取消") { model.dismissRename() }
                Button("保存") { model.commitRename() }
                    .buttonStyle(.borderedProminent)
            }
        }
        .padding(24)
    }
}

/// Platform events cover the stock scene only for the lifetime of a dialog.
private struct NativeHostSurface: View {
    @ObservedObject var model: ShellModel

    var body: some View {
        ZStack(alignment: .bottom) {
            Color.clear
            if model.presentsPlatformDialog {
                Color.black.opacity(0.25).ignoresSafeArea()
                dialog
                    .frame(maxWidth: 380)
                    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 16))
                    .padding(24)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                    .accessibilityAddTraits(.isModal)
            }
            if let notice = model.hostNotice {
                Text(notice)
                    .font(.footnote)
                    .padding(.horizontal, 16)
                    .padding(.vertical, 8)
                    .background(.regularMaterial, in: Capsule())
                    .padding()
                    .allowsHitTesting(false)
            }
        }
    }

    @ViewBuilder
    private var dialog: some View {
        if model.loop.page == .result {
            VStack(spacing: 12) {
                Text(model.resultTitle.isEmpty ? "对局结束" : model.resultTitle).font(.headline)
                Text(model.resultMessage).multilineTextAlignment(.center)
                Button(model.resultAction.isEmpty ? "返回大厅" : model.resultAction) {
                    model.completeResultAndReturnHome()
                }.buttonStyle(.borderedProminent)
            }
            .padding(24)
        } else {
            VStack(spacing: 12) {
                Text("退出本局？").font(.headline)
                Text("返回大厅后可以选择 AI 并开始新对局。").multilineTextAlignment(.center)
                HStack {
                    Button("继续对局") { model.showExitConfirm = false }
                    Button("返回大厅") {
                        model.showExitConfirm = false
                        model.leaveMatch()
                    }.buttonStyle(.borderedProminent)
                }
            }
            .padding(24)
        }
    }
}

// MARK: - In-client installation (no @main; called by the dylib constructor)

private var gOverlayWindow: UIWindow?
private var gModel: ShellModel?
private var gBattleControlsWindow: UIWindow?

private final class NativeHostWindow: UIWindow {
    weak var model: ShellModel?

    override var canBecomeKey: Bool { false }

    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? {
        guard model?.presentsPlatformDialog == true else { return nil }
        return super.hitTest(point, with: event)
    }

}

/// Only the battle action intercepts touches; the rest reaches the real game.
private final class BattleControlsWindow: UIWindow {
    override var canBecomeKey: Bool { false }

    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? {
        let hit = super.hitTest(point, with: event)
        return hit === rootViewController?.view ? nil : hit
    }
}

@discardableResult
private func showNativeBattle(model: ShellModel) -> Bool {
    precondition(Thread.isMainThread)
    guard let shell = gOverlayWindow, let scene = shell.windowScene else { return false }
    let candidates = scene.windows.filter {
        $0 !== shell && $0 !== gBattleControlsWindow && !$0.isHidden && $0.rootViewController != nil
    }.sorted { $0.windowLevel.rawValue < $1.windowLevel.rawValue }
    guard let nativeWindow = candidates.first else { return false }
    let nativeHome = shell is NativeHostWindow

    let controls = BattleControlsWindow(windowScene: scene)
    controls.windowLevel = nativeHome ? shell.windowLevel - 1 : shell.windowLevel
    controls.backgroundColor = .clear
    let controller = UIViewController()
    controller.view.backgroundColor = .clear
    let button = UIButton(type: .system)
    var config = UIButton.Configuration.tinted()
    config.title = nativeHome ? "退出本局" : "回外壳（保留对局）"
    config.baseBackgroundColor = .systemBackground
    config.baseForegroundColor = .label
    config.cornerStyle = .capsule
    button.configuration = config
    button.accessibilityIdentifier = nativeHome ? "shell.request-exit" : "shell.return-to-lobby"
    button.translatesAutoresizingMaskIntoConstraints = false
    button.addAction(UIAction { [weak model] _ in
        if nativeHome { model?.requestExit() } else { model?.returnToLobby() }
    }, for: .touchUpInside)
    controller.view.addSubview(button)
    NSLayoutConstraint.activate([
        button.leadingAnchor.constraint(equalTo: controller.view.safeAreaLayoutGuide.leadingAnchor, constant: 12),
        button.topAnchor.constraint(equalTo: controller.view.safeAreaLayoutGuide.topAnchor, constant: 8),
        button.heightAnchor.constraint(greaterThanOrEqualToConstant: 44)
    ])
    controls.rootViewController = controller
    gBattleControlsWindow = controls
    if !nativeHome {
        shell.isHidden = true
        nativeWindow.makeKey()
    }
    controls.isHidden = false // deliberately not key: native game owns input/focus
    return true
}

private func restoreShellOverlay() {
    precondition(Thread.isMainThread)
    gBattleControlsWindow?.isHidden = true
    gBattleControlsWindow = nil
    guard let window = gOverlayWindow, !(window is NativeHostWindow) else { return }
    window.makeKeyAndVisible()
}

private func foregroundWindowScene() -> UIWindowScene? {
    let scenes = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
    let active = scenes.first { $0.activationState == .foregroundActive }
    return active ?? scenes.first
}

@discardableResult
private func installOverlay() -> Bool {
    if gOverlayWindow != nil { return true }
    guard let scene = foregroundWindowScene(), !scene.windows.isEmpty else { return false }
    let nativeHome = flshell_uses_native_home() != 0
    if nativeHome && scene.keyWindow?.rootViewController == nil { return false }
    let model = ShellModel(usesNativeHome: nativeHome)
    gModel = model
    model.boot()
    if nativeHome {
        let host = UIHostingController(rootView: NativeHostSurface(model: model))
        host.view.backgroundColor = .clear
        let window = NativeHostWindow(windowScene: scene)
        window.model = model
        window.windowLevel = .alert + 1
        window.backgroundColor = .clear
        window.rootViewController = host
        gOverlayWindow = window
        window.isHidden = false
    } else {
        ShellE2E.startIfRequested(model: model)   // env-gated (NR_SHELL_E2E)
        let host = UIHostingController(rootView: ShellSurfaceView(model: model))
        host.view.backgroundColor = .systemBackground
        let window = UIWindow(windowScene: scene)
        window.windowLevel = .alert + 10_000_000
        window.rootViewController = host
        gOverlayWindow = window
        window.makeKeyAndVisible()
    }
    NSLog("[flshell] %@ attached scene=%@ port=%d", nativeHome ? "native host" : "diagnostic overlay",
          scene.session.persistentIdentifier, Int(model.port))
    return true
}

@_cdecl("flshell_install")
public func flshell_install() {
    if !Thread.isMainThread {
        DispatchQueue.main.async { flshell_install() }
        return
    }
    var tries = 0
    Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { timer in
        tries += 1
        if installOverlay() || tries > 480 { timer.invalidate() }
    }
}

@_cdecl("flshell_set_port")
public func flshell_set_port(_ port: Int32) {
    gModel?.port = port
}
