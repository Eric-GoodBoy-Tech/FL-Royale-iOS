// ShellE2E.swift — env-gated scripted product-loop pass for the Simulator E2E
// (G-07 deliverable: one fake-terminated product-loop pass on one launch).
//
// WHAT THIS IS: a test harness compiled INTO the shipped shell dylib. It is
// INERT unless the process environment carries `NR_SHELL_E2E=1|2` (only the
// E2E runner sets it). It performs the SAME `ShellModel` actions the UI
// buttons invoke (openDeckBuilder / setCardId / saveDecks / openAISelect /
// selectAI / battleWithSelectedAI / finishMatch / requestExit / returnToLobby),
// one step at a time.
//
// SYNCHRONIZATION (host <-> app, both directions, all on disk):
//   app -> host : append one JSON line per stage to `Documents/shell-e2e.jsonl`
//   host -> app : after the screenshot for a stage, write the stage name to
//                 `Documents/.e2e-ack`; the app waits (<= 10 s) before the next
//                 step, so every screenshot is of a STABLE page state.
//
// WHY NOT REAL TOUCH EVENTS: the box has no host-side Simulator touch tooling
// (no XCUITest runner, no idb, no cliclick — checked), so the drive is an
// in-process scripted pass through the exact same model mutations the buttons
// call, plus a programmatic scroll of the overlay's real UIScrollView (the
// same interaction a swipe would produce). The UI updates because the model is
// the SwiftUI source of truth; every stage is a real screenshot of the
// rendered page. The battle outcome is fed by the driver (a fake terminal):
// F26's real `read_battle_result` depends on G-02 and is out of scope here.
//
// This file is NOT product logic. DeckStore.swift / ProductLoop.swift remain
// byte-identical to the source-of-truth skeleton (`evidence/shell-product`).

import Foundation
import UIKit

enum ShellE2E {
    static let stageLogName = "shell-e2e.jsonl"
    static let doneName = "shell-e2e-done.json"
    static let ackName = ".e2e-ack"

    /// The deck edit performed by phase 1: slot 1 -> a distinct battle-card id
    /// (same 26xxxxxx namespace as the canonical deck, not present in it), so
    /// the restart re-read is unambiguous and visible in the top of the page.
    static let editedSlot = 0
    static let editedCardId = 26000007

    /// F41: the model the pass picks in AI-select.
    static let pickedModelId = "active_il"

    private static let ackTimeout: TimeInterval = 10.0

    /// Called from `installOverlay()` on the main thread right after `model.boot()`.
    static func startIfRequested(model: ShellModel) {
        guard let phase = ProcessInfo.processInfo.environment["NR_SHELL_E2E"], !phase.isEmpty else { return }
        // The loop under test is driven through the same ShellModel actions as
        // the UI; the shell no longer starts a boot-time headless configure, so
        // there is no warm-up timer to stop here.
        stage("driver-armed", model: model, extra: ["phase": phase])
        drive(model: model, phase: phase)
    }

    private static func drive(model: ShellModel, phase: String) {
        switch phase {
        case "1": drivePhase1(model: model)
        case "2": drivePhase2(model: model)
        default: stage("driver-unknown-phase", model: model, extra: ["phase": phase])
        }
    }

    // MARK: - Phase 1: lobby -> deck builder -> edit -> save

    private static func drivePhase1(model: ShellModel) {
        steps([
            (5.0, "lobby-visible", "top", nil),
            (0.5, "deck-builder-open", "top", { model.openDeckBuilder() }),
            (0.5, "deck-edited", "top", { model.setCardId(editedCardId, at: editedSlot) }),
            (0.5, "deck-saved", "notice", { model.saveDecks() }),
            (0.5, "phase1-complete", nil, nil),
        ], model: model)
    }

    // MARK: - Phase 2: restart re-read -> AI select -> match -> result -> exit -> lobby

    private static func drivePhase2(model: ShellModel) {
        steps([
            (5.0, "restart-lobby", "top", nil),
            (0.5, "restart-deck-builder", "top", { model.openDeckBuilder() }),
            (0.5, "ai-select-open", "top", { model.openAISelect() }),
            (0.5, "ai-picked", "top", { model.selectAI(pickedModelId) }),
            (0.5, "match-handoff", "top", { model.battleWithSelectedAI() }),
            (1.0, "result-win", nil, { model.finishMatch(.win) }),
            (0.5, "result-loss", nil, { model.finishMatch(.loss) }),
            (0.5, "result-draw", nil, { model.finishMatch(.draw) }),
            (0.5, "result-deckIncomplete", nil, { model.finishMatch(.deckIncomplete) }),
            (0.8, "exit-dialog", nil, { model.requestExit() }),
            (0.5, "result-cannotContinue", nil, {
                model.showExitConfirm = false
                model.finishMatch(.cannotContinue)
            }),
            (0.8, "lobby-returned", "top", { model.returnToLobby() }),
            (0.5, "phase2-complete", nil, nil),
        ], model: model)
    }

    // MARK: - step machinery (main thread; UI observes every mutation)

    private static func steps(_ items: [(delay: Double, name: String, scroll: String?, action: (() -> Void)?)],
                              model: ShellModel) {
        var rest = items
        func runNext() {
            guard !rest.isEmpty else { return }
            let item = rest.removeFirst()
            DispatchQueue.main.asyncAfter(deadline: .now() + item.delay) {
                item.action?()
                stage(item.name, model: model)
                if let s = item.scroll {
                    // give SwiftUI a beat to materialize the new state (e.g. the save
                    // notice) before locating + scrolling to it
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { scrollOverlay(s) }
                }
                if item.name == "phase1-complete" || item.name == "phase2-complete" {
                    finish(model: model, lastStage: item.name)
                    return
                }
                waitForAck(item.name) { runNext() }
            }
        }
        runNext()
    }

    /// Blocks (off-main) until the host writes the current stage name to
    /// `Documents/.e2e-ack`, or the ack timeout elapses (logged honestly).
    private static func waitForAck(_ name: String, completion: @escaping () -> Void) {
        DispatchQueue.global(qos: .utility).async {
            let deadline = Date().addingTimeInterval(ackTimeout)
            while Date() < deadline {
                if let docs = docsURL(),
                   let text = try? String(contentsOf: docs.appendingPathComponent(ackName), encoding: .utf8),
                   text.trimmingCharacters(in: .whitespacesAndNewlines) == name {
                    DispatchQueue.main.async { completion() }
                    return
                }
                Thread.sleep(forTimeInterval: 0.1)
            }
            DispatchQueue.main.async {
                NSLog("[flshell-e2e] ack-timeout stage=%@ (proceeding)", name)
                completion()
            }
        }
    }

    // MARK: - overlay scroll (the same interaction a swipe produces)

    /// The product-face overlay is the only window at alert+10M level.
    private static func overlayWindow() -> UIWindow? {
        UIApplication.shared.connectedScenes
            .compactMap { $0 as? UIWindowScene }
            .flatMap { $0.windows }
            .first { $0.windowLevel.rawValue > UIWindow.Level.alert.rawValue + 1_000_000 }
    }

    private static func findScrollView(_ view: UIView) -> UIScrollView? {
        if let sv = view as? UIScrollView, sv.contentSize.height > sv.bounds.height + 20 {
            return sv
        }
        for sub in view.subviews {
            if let found = findScrollView(sub) { return found }
        }
        return nil
    }

    private static func findAccessibilityElement(_ root: UIView,
                                               matching: (String) -> Bool) -> UIAccessibilityElement? {
        func walk(_ object: Any) -> UIAccessibilityElement? {
            if let element = object as? UIAccessibilityElement {
                if let label = element.accessibilityLabel, matching(label) { return element }
            }
            if let view = object as? UIView {
                if let elements = view.accessibilityElements {
                    for element in elements { if let hit = walk(element) { return hit } }
                }
                for sub in view.subviews { if let hit = walk(sub) { return hit } }
            }
            return nil
        }
        return walk(root)
    }

    private static func setBottom(_ sv: UIScrollView) {
        let maxY = max(0, sv.contentSize.height + sv.adjustedContentInset.bottom - sv.bounds.height)
        sv.setContentOffset(CGPoint(x: 0, y: maxY), animated: false)
    }

    private static func scrollOverlay(_ mode: String) {
        guard let root = overlayWindow()?.rootViewController?.view,
              let sv = findScrollView(root) else { return }
        switch mode {
        case "bottom":
            setBottom(sv)
        case "notice":
            // prefer the save notice itself, else the Save deck button; SwiftUI
            // provides accessibility frames even for below-the-fold content.
            if let element = findAccessibilityElement(root, matching: { $0.contains("saved 2 decks") || $0 == "Save deck" }) {
                let frame = sv.convert(element.accessibilityFrame, from: nil)
                if frame.width > 1, frame.height > 1 {
                    sv.scrollRectToVisible(frame.insetBy(dx: 0, dy: -70), animated: false)
                    return
                }
            }
            setBottom(sv)
        default:
            sv.setContentOffset(CGPoint(x: 0, y: -sv.adjustedContentInset.top), animated: false)
        }
    }

    // MARK: - stage log

    private static func docsURL() -> URL? {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first
    }

    private static func stage(_ name: String, model: ShellModel, extra: [String: Any] = [:]) {
        var payload: [String: Any] = [
            "t": Date().timeIntervalSince1970,
            "stage": name,
            "pid": ProcessInfo.processInfo.processIdentifier,
            "page": model.loop.page.rawValue,
            "deckName": model.loop.selectedDeck.name,
            "deckCardIds": model.loop.selectedDeck.cardIds,
            "deckCount": model.loop.decks.count,
            "selectedAIModelId": model.loop.selectedAIModelId,
            "pendingAIModelId": model.loop.pendingAIModelId ?? "",
            "lastConfigureModelId": model.loop.lastRequest?.modelId ?? "",
            "lastConfigureDeck": model.loop.lastRequest?.deckName ?? "",
            "outcome": model.loop.lastOutcome?.rawValue ?? "",
            "dialogShown": model.showExitConfirm,
            "deckNotice": model.deckNotice ?? "",
        ]
        for (key, value) in extra { payload[key] = value }
        writeLine(payload, to: stageLogName)
        NSLog("[flshell-e2e] stage=%@ page=%@ outcome=%@", name, model.loop.page.rawValue,
              model.loop.lastOutcome?.rawValue ?? "-")
    }

    private static func finish(model: ShellModel, lastStage: String) {
        let payload: [String: Any] = [
            "t": Date().timeIntervalSince1970,
            "lastStage": lastStage,
            "pid": ProcessInfo.processInfo.processIdentifier,
            "page": model.loop.page.rawValue,
            "deckCardIds": model.loop.selectedDeck.cardIds,
            "selectedAIModelId": model.loop.selectedAIModelId,
            "pendingAIModelId": model.loop.pendingAIModelId ?? "",
            "outcome": model.loop.lastOutcome?.rawValue ?? "",
        ]
        writeLine(payload, to: doneName)
        NSLog("[flshell-e2e] done lastStage=%@", lastStage)
    }

    private static func writeLine(_ payload: [String: Any], to name: String) {
        guard let docs = docsURL(),
              let data = try? JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys]) else { return }
        var line = data
        line.append(0x0A)
        let url = docs.appendingPathComponent(name)
        if !FileManager.default.fileExists(atPath: url.path) {
            try? line.write(to: url, options: .atomic)
            return
        }
        guard let handle = try? FileHandle(forWritingTo: url) else { return }
        defer { try? handle.close() }
        _ = try? handle.seekToEnd()
        try? handle.write(contentsOf: line)
        try? handle.synchronize()
    }
}
