// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-FileCopyrightText: 2026 EPAM Systems, Inc.
// SPDX-License-Identifier: MIT
import AppKit
import Foundation
import Darwin

// Pure receipt projection: no control command and no mode inferred from a click.
func confirmedSceneMode(_ result: [String: Any]?, kind: String) -> (mode: String, reason: String)? {
    guard ["return_to_road", "brake", "tire"].contains(kind),
          let facts = result?["data"] as? [String: Any],
          let state = facts["state"] as? String,
          ["COMPLETED", "FAILED", "ABORTED"].contains(state),
          result?["operation"] as? String == (kind == "return_to_road" ? "simulation.return-to-road" : "simulation.exercise"),
          facts["kind"] as? String == kind, facts["currentVehicle"] as? String == "test",
          facts["physicalStop"] as? String == "CONFIRMED" else { return nil }
    if kind == "return_to_road" && state == "COMPLETED" {
        guard facts["driveMode"] as? String == "MANUAL", facts["autopilotStarted"] as? Bool == false else { return nil }
        return ("manual", "manual_ready")
    }
    // Demo Control emits this terminal receipt only after confirmed Safe Stop
    // and release of the same scene operation. Stationary Manual is above.
    return ("safe_stop", "")
}
// End receipt projection.

// Only a known preflight rejection proves that no scene command was sent.
// Other failures retain their pending identity for reconciliation.
func scenePreflightMessage(_ result: [String: Any]?, kind: String) -> String? {
    guard ["return_to_road", "brake", "tire"].contains(kind),
          result?["operation"] as? String == (kind == "return_to_road" ? "simulation.return-to-road" : "simulation.exercise"),
          result?["state"] as? String == "BLOCKED",
          result?["message"] as? String == "SIMULATION_EXERCISE_REQUIRES_SELECTED_TEST" else { return nil }
    return "Not started · provision and connect Test first. Driving mode unchanged."
}
// End preflight projection.

struct Control: Encodable {
    let throttle: Double
    let brake: Double
    let steering: Double
    let gear: String?
}

// Stable native UI semantics, independent of captions and desktop coordinates.
// This guard mirrors the existing mouse dispatch, not a new vehicle authority.
enum DrivingButton: String, CaseIterable {
    case safeStop = "driving.safe-stop"
    case autopilot = "driving.autopilot"
    case brake = "driving.brake-maneuver"
    case tire = "driving.tire-maneuver"
    case road = "driving.return-to-road"

    var label: String {
        switch self {
        case .safeStop: return "Safe Stop"
        case .autopilot: return "Autopilot"
        case .brake: return "Brake maneuver"
        case .tire: return "Tire maneuver"
        case .road: return "Return to road"
        }
    }

    func enabled(sceneBusy: Bool, hasScenes: Bool) -> Bool {
        switch self {
        case .safeStop: return true
        case .autopilot: return !sceneBusy
        case .brake, .tire, .road: return hasScenes && !sceneBusy
        }
    }

    func presented(hasScenes: Bool) -> Bool {
        switch self {
        case .brake, .tire, .road: return hasScenes
        case .safeStop, .autopilot: return true
        }
    }
}
// End stable native UI semantics.

final class DrivingButtonElement: NSAccessibilityElement {
    weak var control: ControlView?
    let button: DrivingButton

    init(_ button: DrivingButton, control: ControlView) {
        self.button = button
        self.control = control
        super.init()
    }
    override func isAccessibilityElement() -> Bool { true }
    override func accessibilityRole() -> NSAccessibility.Role? { .button }
    override func accessibilityIdentifier() -> String? { button.rawValue }
    override func accessibilityLabel() -> String? { button.label }
    override func accessibilityParent() -> Any? { control }
    override func accessibilityFrame() -> NSRect {
        guard let control, control.window != nil else { return .zero }
        return NSAccessibility.screenRect(fromView: control, rect: control.buttonRect(button))
    }
    override func isAccessibilityEnabled() -> Bool {
        guard let control else { return false }
        return button.enabled(sceneBusy: control.sceneBusy, hasScenes: control.onScene != nil)
    }
    override func accessibilityPerformPress() -> Bool {
        control?.activate(button) ?? false
    }
}

func jsonLine(_ event: String, fields: [String: Any] = [:]) {
    var record = fields
    record["source"] = "keyboard_control_ui"
    record["event"] = event
    if let data = try? JSONSerialization.data(withJSONObject: record, options: [.sortedKeys]),
       let text = String(data: data, encoding: .utf8) {
        print(text)
        fflush(stdout)
    }
}

final class ControlView: NSView {
    // Fixed palette shared with native telemetry, independent of macOS theme.
    private let ink = NSColor(calibratedWhite: 0.94, alpha: 1)
    private let muted = NSColor(calibratedRed: 0.64, green: 0.71, blue: 0.77, alpha: 1)
    private let surface = NSColor(calibratedRed: 0.10, green: 0.14, blue: 0.18, alpha: 1)
    var mode = "safe_stop"
    var awaitingOperator = false
    var availableModes = Set(["safe_stop", "manual", "autopilot"])
    var connected = false
    var statusDetail = "CONNECTING..."
    var throttle = 0.0
    var brake = 1.0
    var steering = 0.0
    private let manualGears = ProcessInfo.processInfo.environment["SDV_DRIVING_GEARS"] == "1"
    private var selectedGear = "N"
    private let gears = ["P", "R", "N", "D"]
    private var canSelectGear: Bool {
        manualGears && mode == "manual" && !awaitingOperator &&
            !sceneBusy && !pressed.contains(126)
    }

    private func gearRect(_ index: Int) -> NSRect {
        NSRect(x: 174 + 82 * index, y: 76, width: 72, height: 32)
    }

    private func selectGear(_ value: String) {
        guard canSelectGear else { return }
        selectedGear = value
        needsDisplay = true
    }
    var pressed = Set<UInt16>()
    var onControl: ((Control) -> Void)?
    var onMode: ((String) -> Void)?
    var onExit: (() -> Void)?
    var onConnectivity: (() -> Void)?
    var onScene: ((String) -> Void)?
    var sceneBusy = false
    var sceneDetail = "Repositions the car; keeps models and advisory state."
    // The only gap between scene buttons (y >= 138) and network (y <= 122).
    let sceneCaptionRect = NSRect(x: 18, y: 124, width: 484, height: 12)
    private let roadRect = NSRect(x: 18, y: 138, width: 156, height: 36)
    private let brakeTestRect = NSRect(x: 182, y: 138, width: 156, height: 36)
    private let tireTestRect = NSRect(x: 346, y: 138, width: 156, height: 36)
    var externalState = "UNKNOWN"
    var externalReadAt: TimeInterval = 0
    var externalBusy = false
    private var connectivityRect: NSRect {
        NSRect(x: 18, y: onScene != nil ? 86 : availableModes.contains("scenario") ? 152 : 112,
               width: 484, height: onScene != nil ? 36 : availableModes.contains("scenario") ? 30 : 48)
    }
    private var lastUpdate = ProcessInfo.processInfo.systemUptime

    var compact = false
    var compactSpeed: Double?
    var compactUpdatedAt: TimeInterval = 0
    private var statusRect: NSRect {
        NSRect(x: 24, y: compact ? 118 : 526, width: 472, height: compact ? 33 : 52)
    }
    private let scenarioButtonRect = NSRect(x: 18, y: 94, width: 484, height: 54)
    private let manualButtonRect = NSRect(x: 18, y: 22, width: 150, height: 48)
    private let autopilotButtonRect = NSRect(x: 185, y: 22, width: 150, height: 48)
    private let stopButtonRect = NSRect(x: 352, y: 22, width: 150, height: 48)
    private let throttleKeyRect = NSRect(x: 190, y: 456, width: 140, height: 44)
    private let steerLeftKeyRect = NSRect(x: 24, y: 406, width: 140, height: 44)
    private let steerRightKeyRect = NSRect(x: 356, y: 406, width: 140, height: 44)
    private let brakeKeyRect = NSRect(x: 190, y: 356, width: 140, height: 44)

    override var acceptsFirstResponder: Bool { true }

    private lazy var accessibleButtons = DrivingButton.allCases.map { DrivingButtonElement($0, control: self) }
    override func isAccessibilityElement() -> Bool { true }
    override func accessibilityRole() -> NSAccessibility.Role? { .group }
    override func accessibilityIdentifier() -> String { "driving.controls" }
    override func accessibilityLabel() -> String? { "Driving Control" }
    override func accessibilityChildren() -> [Any]? {
        accessibleButtons.filter { $0.button.presented(hasScenes: onScene != nil) }
    }
    override func accessibilityHitTest(_ point: NSPoint) -> Any? {
        for element in accessibleButtons where element.accessibilityFrame().contains(point) {
            if !element.button.presented(hasScenes: onScene != nil) { continue }
            return element
        }
        return super.accessibilityHitTest(point)
    }

    func buttonRect(_ button: DrivingButton) -> NSRect {
        switch button {
        case .safeStop: return stopButtonRect
        case .autopilot: return autopilotButtonRect
        case .brake: return brakeTestRect
        case .tire: return tireTestRect
        case .road: return roadRect
        }
    }

    @discardableResult func activate(_ button: DrivingButton) -> Bool {
        guard button.enabled(sceneBusy: sceneBusy, hasScenes: onScene != nil) else { return false }
        switch button {
        case .safeStop: onMode?("safe_stop")
        case .autopilot: onMode?("autopilot")
        case .brake: onScene?("brake")
        case .tire: onScene?("tire")
        case .road: onScene?("return_to_road")
        }
        return true
    }

    override func setFrameSize(_ newSize: NSSize) {
        super.setFrameSize(newSize)
        // Keep the existing drawing and hit-test coordinates in one logical canvas.
        setBoundsSize(NSSize(width: 520, height: compact ? 165 : 600))
    }

    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        window?.makeFirstResponder(self)
        Timer.scheduledTimer(withTimeInterval: 0.05, repeats: true) { [weak self] _ in
            self?.tick()
        }
    }

    override func keyDown(with event: NSEvent) {
        if sceneBusy && ![49, 53].contains(event.keyCode) { return }
        switch event.keyCode {
        case 36, 76, 46:
            if availableModes.contains("manual") { onMode?("manual") }  // Enter or M
        case 0:
            if availableModes.contains("autopilot") { onMode?("autopilot") }  // A
        case 1:
            if availableModes.contains("scenario") { onMode?("scenario") }  // S
        case 35, 15, 45, 2:
            if !event.isARepeat {
                switch event.keyCode {
                case 35: selectGear("P")
                case 15: selectGear("R")
                case 45: selectGear("N")
                default: selectGear("D")
                }
            }
        case 49: onMode?("safe_stop")            // Space
        case 53: onExit?()                        // Escape
        case 123, 124, 125, 126:
            if mode == "manual" && !awaitingOperator { pressed.insert(event.keyCode) }
        default: super.keyDown(with: event)
        }
    }

    override func keyUp(with event: NSEvent) {
        pressed.remove(event.keyCode)
    }

    func setConnected() {
        connected = true
        setMode("safe_stop")
    }

    func setAvailableModes(_ modes: [String]) {
        availableModes = Set(modes)
        availableModes.insert("safe_stop")
        needsDisplay = true
    }

    func setMode(_ selected: String, reason: String = "") {
        if mode != selected { selectedGear = "N" }
        mode = selected
        awaitingOperator = selected == "manual" && reason == "manual_ready"
        pressed.removeAll()
        if selected == "manual" {
            statusDetail = awaitingOperator
                ? "READY — SELECT MANUAL OR AUTOPILOT"
                : "MANUAL CONTROL — ARROWS ACTIVE"
            throttle = 0
            brake = awaitingOperator ? 1 : 0
            steering = 0
        } else if selected == "autopilot" {
            statusDetail = "AUTOPILOT — MODE SELECTED"
            throttle = 0
            brake = 0
            steering = 0
        } else if selected == "scenario" {
            statusDetail = reason == "exercise_tire"
                ? "TIRE TEST MANEUVER — RUNNING"
                : "SCRIPTED BRAKE SCENARIO — RUNNING"
            throttle = 0
            brake = 0
            steering = 0
        } else {
            if reason == "scenario_complete" {
                statusDetail = "SCENARIO PASSED — PRESS M, A, OR S TO RESTART"
            } else if reason == "scenario_failed" {
                statusDetail = "SCENARIO FAILED — SAFE STOP ACTIVE"
            } else {
                statusDetail = connected
                    ? "SAFE STOP — SELECT A DRIVING MODE"
                    : "SAFE STOP — CONNECTION LOST"
            }
            throttle = 0
            brake = 1
            steering = 0
        }
        needsDisplay = true
    }

    func requestingMode(_ requested: String) {
        statusDetail = requested == "scenario"
            ? "RESETTING AND STARTING SCRIPTED SCENARIO..."
            : requested == "autopilot"
            ? "SWITCHING TO AUTOPILOT..."
            : requested == "manual"
                ? "SWITCHING TO MANUAL CONTROL..."
                : "SELECTING SAFE STOP..."
        needsDisplay = true
    }

    func rejectMode(_ rejected: String) {
        if rejected == "autopilot" {
            statusDetail = "AUTOPILOT UNAVAILABLE — RETURN TO ROAD"
        } else if rejected == "scenario" {
            statusDetail = "SCRIPTED SCENARIO UNAVAILABLE"
        } else {
            statusDetail = "MODE CHANGE FAILED"
        }
        needsDisplay = true
    }

    func connectionLost() {
        connected = false
        setMode("safe_stop")
    }

    private func approach(_ current: Double, _ target: Double, _ delta: Double) -> Double {
        target > current ? min(target, current + delta) : max(target, current - delta)
    }

    private func tick() {
        let now = ProcessInfo.processInfo.systemUptime
        let elapsed = max(0, min(now - lastUpdate, 0.25))
        lastUpdate = now
        // The controller holds full brake until an explicit driving-mode choice.
        // No neutral command may release that brake or end manual_ready.
        if awaitingOperator || sceneBusy { return }
        if mode == "manual" && !(window?.isKeyWindow ?? false) {
            onMode?("safe_stop")
            return
        }
        if mode == "manual" {
            let braking = pressed.contains(125)
            let throttleTarget = pressed.contains(126) && !braking ? 0.55 : 0.0
            let brakeTarget = braking ? 0.75 : 0.0
            brake = approach(brake, brakeTarget, 3.0 * elapsed)
            // The protocol forbids overlapping pedals, including the release
            // ramp after the operator has already let go of the brake key.
            throttle = braking || brake > 0 ? 0 : approach(throttle, throttleTarget, 1.25 * elapsed)
            let steeringTarget: Double
            if pressed.contains(123) && !pressed.contains(124) {
                steeringTarget = -0.55
            } else if pressed.contains(124) && !pressed.contains(123) {
                steeringTarget = 0.55
            } else {
                steeringTarget = 0
            }
            steering = approach(
                steering,
                steeringTarget,
                (steeringTarget == 0 ? 2.8 : 1.6) * elapsed
            )
            onControl?(Control(throttle: throttle, brake: brake, steering: steering,
                               gear: manualGears ? selectedGear : nil))
        }
        needsDisplay = true
    }

    override func mouseDown(with event: NSEvent) {
        let point = convert(event.locationInWindow, from: nil)
        if compact && manualGears,
           let index = gears.indices.first(where: { gearRect($0).contains(point) }) {
            selectGear(gears[index])
            return
        }
        // The same current rectangles/guards back mouse and Accessibility input.
        if let button = DrivingButton.allCases.first(where: {
            $0.presented(hasScenes: onScene != nil) && buttonRect($0).contains(point)
        }) {
            activate(button)
        } else if !sceneBusy && manualButtonRect.contains(point) {
            onMode?("manual")
        } else if onScene == nil && !sceneBusy && availableModes.contains("scenario") && scenarioButtonRect.contains(point) {
            onMode?("scenario")
        } else if onConnectivity != nil && !externalBusy && connectivityRect.contains(point) {
            onConnectivity?()
        }
    }

    private func text(
        _ value: String,
        x: CGFloat,
        y: CGFloat,
        size: CGFloat,
        color: NSColor,
        bold: Bool = false,
        alignment: NSTextAlignment = .left,
        width: CGFloat = 432
    ) {
        let paragraph = NSMutableParagraphStyle()
        paragraph.alignment = alignment
        let font = bold ? NSFont.boldSystemFont(ofSize: size) : NSFont.systemFont(ofSize: size)
        value.draw(
            in: NSRect(x: x, y: y, width: width, height: 50),
            withAttributes: [.font: font, .foregroundColor: color, .paragraphStyle: paragraph]
        )
    }

    private func centeredText(
        _ value: String,
        in rect: NSRect,
        size: CGFloat,
        color: NSColor,
        bold: Bool = false
    ) {
        let font = bold ? NSFont.boldSystemFont(ofSize: size) : NSFont.systemFont(ofSize: size)
        let attributes: [NSAttributedString.Key: Any] = [
            .font: font,
            .foregroundColor: color,
        ]
        let measured = value.size(withAttributes: attributes)
        value.draw(
            at: NSPoint(x: rect.midX - measured.width / 2, y: rect.midY - measured.height / 2),
            withAttributes: attributes
        )
    }

    private func roundedCard(
        _ rect: NSRect,
        fill: NSColor,
        border: NSColor,
        lineWidth: CGFloat = 1
    ) {
        let path = NSBezierPath(roundedRect: rect, xRadius: 8, yRadius: 8)
        fill.setFill()
        path.fill()
        border.setStroke()
        path.lineWidth = lineWidth
        path.stroke()
    }

    private func keycap(_ title: String, rect: NSRect, enabled: Bool) {
        roundedCard(
            rect,
            fill: enabled
                ? NSColor(calibratedRed: 0.16, green: 0.23, blue: 0.29, alpha: 1)
                : surface,
            border: enabled
                ? NSColor(calibratedRed: 0.39, green: 0.56, blue: 0.68, alpha: 1)
                : NSColor(calibratedWhite: 0.23, alpha: 1),
            lineWidth: enabled ? 1.5 : 1
        )
        centeredText(
            title,
            in: rect,
            size: 13,
            color: enabled ? ink : muted,
            bold: true
        )
    }

    private func actionButton(
        _ title: String,
        rect: NSRect,
        fill: NSColor,
        border: NSColor,
        textColor: NSColor,
        selected: Bool
    ) {
        let background = selected ? border.withAlphaComponent(0.28) : surface
        roundedCard(rect, fill: background, border: border, lineWidth: selected ? 3 : 1.5)
        centeredText(title, in: rect, size: 12, color: ink, bold: true)
    }

    override func draw(_ dirtyRect: NSRect) {
        NSColor(calibratedRed: 0.065, green: 0.085, blue: 0.11, alpha: 1).setFill()
        bounds.fill()

        let statusFill: NSColor
        let statusBorder: NSColor
        if mode == "manual" {
            statusFill = NSColor(calibratedRed: 0.82, green: 0.93, blue: 0.85, alpha: 1)
            statusBorder = NSColor(calibratedRed: 0.25, green: 0.61, blue: 0.34, alpha: 1)
        } else if mode == "autopilot" {
            statusFill = NSColor(calibratedRed: 0.82, green: 0.89, blue: 0.97, alpha: 1)
            statusBorder = NSColor(calibratedRed: 0.20, green: 0.46, blue: 0.75, alpha: 1)
        } else if mode == "scenario" {
            statusFill = NSColor(calibratedRed: 0.93, green: 0.87, blue: 0.98, alpha: 1)
            statusBorder = NSColor(calibratedRed: 0.48, green: 0.28, blue: 0.68, alpha: 1)
        } else {
            statusFill = NSColor(calibratedRed: 0.96, green: 0.84, blue: 0.84, alpha: 1)
            statusBorder = NSColor(calibratedRed: 0.82, green: 0.34, blue: 0.34, alpha: 1)
        }
        roundedCard(statusRect, fill: statusFill.withAlphaComponent(0.10), border: statusBorder, lineWidth: 1.5)
        let status = manualGears && mode == "manual" && !awaitingOperator
            ? "Selected \(selectedGear)   ·   P Park   R Reverse   N Neutral   D Drive" : statusDetail
        centeredText(status, in: statusRect, size: 15, color: ink, bold: true)

        if compact {
            let fresh = ProcessInfo.processInfo.systemUptime - compactUpdatedAt <= 5
            let speed = fresh ? compactSpeed.map { String(format: "%.1f km/h", $0) } : nil
            let summary = speed ?? "NO FRESH TELEMETRY"
            if manualGears {
                centeredText(summary, in: NSRect(x: 18, y: 76, width: 144, height: 32),
                             size: 13, color: ink, bold: true)
                let titles = ["P Park", "R Reverse", "N Neutral", "D Drive"]
                for (index, title) in titles.enumerated() {
                    let selected = mode == "manual" && selectedGear == gears[index]
                    let accent = NSColor.controlAccentColor
                    actionButton(title, rect: gearRect(index),
                                 fill: accent.withAlphaComponent(canSelectGear ? 0.18 : 0.07),
                                 border: accent.withAlphaComponent(canSelectGear ? 0.68 : 0.25),
                                 textColor: canSelectGear ? ink : NSColor.secondaryLabelColor,
                                 selected: selected)
                }
                centeredText("↑ Throttle   ↓ Brake   ← → Steer",
                             in: NSRect(x: 18, y: 4, width: 484, height: 14),
                             size: 11, color: ink, bold: false)
            } else {
                centeredText(summary + "   ·   ↑ Throttle   ↓ Brake   ← → Steer",
                             in: NSRect(x: 18, y: 76, width: 484, height: 30),
                             size: 14, color: ink, bold: true)
            }
        } else {
        let arrowsEnabled = mode == "manual"
        keycap("↑  THROTTLE", rect: throttleKeyRect, enabled: arrowsEnabled)
        keycap("←  STEER LEFT", rect: steerLeftKeyRect, enabled: arrowsEnabled)
        keycap("STEER RIGHT  →", rect: steerRightKeyRect, enabled: arrowsEnabled)
        keycap("↓  BRAKE", rect: brakeKeyRect, enabled: arrowsEnabled)

        if mode == "autopilot" {
            text(
                "VEHICLE CONTROLLED BY TRAFFIC MANAGER",
                x: 44,
                y: 270,
                size: 12,
                color: muted,
                bold: true,
                alignment: .center
            )
        } else if mode == "scenario" {
            text(
                "VEHICLE CONTROLLED BY THE ACTIVE TEST MANEUVER",
                x: 44,
                y: 270,
                size: 12,
                color: muted,
                bold: true,
                alignment: .center
            )
        } else {
            text("THROTTLE", x: 46, y: 302, size: 12, color: muted)
            text(
                String(format: "%.2f", throttle),
                x: 44,
                y: 302,
                size: 13,
                color: ink,
                bold: true,
                alignment: .right
            )
            text("BRAKE", x: 46, y: 274, size: 12, color: muted)
            text(
                String(format: "%.2f", brake),
                x: 44,
                y: 274,
                size: 13,
                color: ink,
                bold: true,
                alignment: .right
            )
            text("STEERING", x: 46, y: 246, size: 12, color: muted)
            text(
                String(format: "%+.2f", steering),
                x: 44,
                y: 246,
                size: 13,
                color: ink,
                bold: true,
                alignment: .right
            )
        }

        text(
            availableModes.contains("scenario")
                ? "S: SCRIPTED/RESTART   M: MANUAL   A: AUTOPILOT   SPACE: STOP   ESC: EXIT"
                : "M / ENTER: MANUAL     A: AUTOPILOT     SPACE: SAFE STOP     ESC: EXIT",
            x: 44,
            y: 205,
            size: 9,
            color: muted,
            alignment: .center
        )
        text(
            "Focus loss stops manual control; scripted and autopilot modes continue.",
            x: 44,
            y: 187,
            size: 10,
            color: muted,
            alignment: .center
        )

        if onConnectivity != nil {
            let fresh = externalReadAt > 0 && ProcessInfo.processInfo.systemUptime - externalReadAt <= 15
            let title = externalBusy ? "EXTERNAL NETWORK · CHANGING…" :
                !fresh && ["ON", "OFF"].contains(externalState) ? "EXTERNAL NETWORK: STALE · CHECK" :
                externalState == "ON" ? "EXTERNAL NETWORK: ON · DISCONNECT" :
                externalState == "OFF" ? "EXTERNAL NETWORK: OFF · RECONNECT" :
                externalState == "NO_VEHICLE" ? "EXTERNAL NETWORK · SELECT A VEHICLE" :
                "EXTERNAL NETWORK: UNKNOWN · CHECK"
            let offline = fresh && externalState == "OFF"
            roundedCard(connectivityRect,
                fill: offline ? NSColor(calibratedRed: 0.30, green: 0.22, blue: 0.12, alpha: 1) : surface,
                border: offline ? .systemOrange : .gray, lineWidth: 1.5)
            centeredText(title, in: connectivityRect, size: 14, color: ink, bold: true)
        }

        if onScene != nil {
            for (title, rect) in [("RETURN TO ROAD",roadRect),("BRAKE MANEUVER",brakeTestRect),("TIRE MANEUVER",tireTestRect)] {
                roundedCard(rect,fill:surface,border:sceneBusy ? .gray : .systemCyan,lineWidth:1)
                centeredText(title,in:rect,size:11,color:sceneBusy ? muted : ink,bold:true)
            }
            NSGraphicsContext.saveGraphicsState()
            NSBezierPath(rect: sceneCaptionRect).addClip()
            centeredText(sceneDetail, in: sceneCaptionRect, size: 9, color: muted)
            NSGraphicsContext.restoreGraphicsState()
        } else if availableModes.contains("scenario") {
            actionButton(
                mode == "scenario" ? "RESTART SCRIPTED SCENARIO" : "START SCRIPTED SCENARIO",
                rect: scenarioButtonRect,
                fill: NSColor(calibratedRed: 0.90, green: 0.82, blue: 0.97, alpha: 1),
                border: NSColor(calibratedRed: 0.48, green: 0.28, blue: 0.68, alpha: 1),
                textColor: NSColor(calibratedRed: 0.34, green: 0.16, blue: 0.54, alpha: 1),
                selected: mode == "scenario"
            )
        }

        }

        actionButton(
            "MANUAL CONTROL",
            rect: manualButtonRect,
            fill: NSColor(calibratedRed: 0.78, green: 0.91, blue: 0.81, alpha: 1),
            border: NSColor(calibratedRed: 0.26, green: 0.62, blue: 0.34, alpha: 1),
            textColor: NSColor(calibratedRed: 0.10, green: 0.42, blue: 0.18, alpha: 1),
            selected: mode == "manual"
        )
        actionButton(
            "AUTOPILOT",
            rect: autopilotButtonRect,
            fill: NSColor(calibratedRed: 0.78, green: 0.87, blue: 0.97, alpha: 1),
            border: NSColor(calibratedRed: 0.20, green: 0.46, blue: 0.75, alpha: 1),
            textColor: NSColor(calibratedRed: 0.10, green: 0.31, blue: 0.58, alpha: 1),
            selected: mode == "autopilot"
        )
        actionButton(
            "SAFE STOP",
            rect: stopButtonRect,
            fill: NSColor(calibratedRed: 0.95, green: 0.80, blue: 0.80, alpha: 1),
            border: NSColor(calibratedRed: 0.78, green: 0.27, blue: 0.27, alpha: 1),
            textColor: NSColor(calibratedRed: 0.65, green: 0.10, blue: 0.10, alpha: 1),
            selected: mode == "safe_stop"
        )
    }
}

// Display panels can consume data and request keyboard focus, never send controls.
protocol DrivingDisplayPanel: AnyObject {
    var disconnected: Bool { get set }
    var needsDisplay: Bool { get set }
    func accept(_ value: [String: Any])
    func close()
}

extension DrivingDisplayPanel { func close() {} }

struct DrivingComposition {
    let content: NSView
    let control: ControlView
    let display: DrivingDisplayPanel
}

func layoutDrivingPanels(control: NSView, display: NSView, bounds: NSRect) {
    let left = bounds.width * 0.44
    control.frame = NSRect(x: 0, y: 0, width: left, height: bounds.height)
    display.frame = NSRect(x: left, y: 0, width: bounds.width - left, height: bounds.height)
}

final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    let command: String
    var process: Process?
    var input: FileHandle?
    var output: FileHandle?
    var outputBuffer = ""
    var view: ControlView!
    var window: NSWindow!
    var closing = false
    var signalSources: [DispatchSourceSignal] = []
    let telemetryCommand: [String]
    var telemetryProcess: Process?
    var telemetryOutput: FileHandle?
    var telemetryBuffer = Data()
    var telemetryView: DrivingDisplayPanel?
    let connectivityCommand: [String]
    let sceneCommand: [String]
    var sceneProcess: Process?
    var scenePendingKind: String?
    var connectivityProcess: Process?
    var connectivityAction = "status"
    var connectivityTarget: String?
    var connectivityReadAt: TimeInterval = 0

    let compositionFactory: (NSRect) -> DrivingComposition
    let windowTitle: String?
    let windowIdentifier: String
    let displayLineLimit: Int
    let displayBufferLimit: Int

    init(command: String, telemetryCommand: [String] = [], connectivityCommand: [String] = [], sceneCommand: [String] = [],
         compositionFactory: @escaping (NSRect) -> DrivingComposition,
         windowTitle: String? = nil, windowIdentifier: String = "driving.window", displayLineLimit: Int = 65535) {
        precondition((1...2097152).contains(displayLineLimit))
        self.compositionFactory = compositionFactory
        self.windowTitle = windowTitle
        self.windowIdentifier = windowIdentifier
        self.displayLineLimit = displayLineLimit
        self.displayBufferLimit = displayLineLimit == 65535 ? 131072 : 2 * (displayLineLimit + 1)
        self.command = command
        self.telemetryCommand = telemetryCommand
        self.connectivityCommand = connectivityCommand
        self.sceneCommand = sceneCommand
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        let compact = ProcessInfo.processInfo.environment["SDV_DRIVING_LAYOUT"] == "compact"
        NSApp.setActivationPolicy(compact ? .accessory : .regular)
        let combined = !compact && !telemetryCommand.isEmpty
        let content: NSView
        if combined {
            let workspace = compositionFactory(NSRect(x: 0, y: 0, width: 1040, height: 600))
            view = workspace.control
            telemetryView = workspace.display
            content = workspace.content
        } else {
            view = ControlView(frame: NSRect(x: 0, y: 0, width: 520, height: compact ? 165 : 600))
            view.compact = compact
            content = view
        }
        if compact {
            let panel = NSPanel(contentRect: content.frame, styleMask: [.titled, .closable, .utilityWindow, .nonactivatingPanel],
                                backing: .buffered, defer: false)
            panel.level = .floating
            panel.isFloatingPanel = true
            panel.hidesOnDeactivate = false
            panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .canJoinAllApplications]
            window = panel
        } else {
            window = NSWindow(contentRect: content.frame,
                styleMask: [.titled, .closable, .miniaturizable, .resizable], backing: .buffered, defer: false)
        }
        window.title = windowTitle ?? (combined ? "CARLA — Driving Control & Telemetry" : "CARLA — Live Driving Control")
        window.setAccessibilityIdentifier(windowIdentifier)
        window.contentView = content
        content.autoresizingMask = [.width, .height]
        window.contentMinSize = compact ? content.frame.size :
            combined ? NSSize(width: 900, height: 470) : NSSize(width: 360, height: 390)
        window.delegate = self
        if let screen = NSScreen.main {
            let frame = screen.visibleFrame
            if compact {
                window.setFrameOrigin(NSPoint(x: frame.maxX - window.frame.width - 18,
                                              y: frame.minY + 18))
            } else {
                window.setFrameOrigin(NSPoint(x: frame.maxX - 550, y: frame.maxY - 640))
            }
        }
        view.onControl = { [weak self] control in self?.send(control) }
        view.onMode = { [weak self] mode in self?.selectMode(mode) }
        view.onExit = { [weak self] in self?.finish() }
        if !sceneCommand.isEmpty { view.onScene = { [weak self] kind in self?.requestScene(kind) } }
        if !connectivityCommand.isEmpty {
            view.onConnectivity = { [weak self] in self?.toggleConnectivity() }
        }
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(lostFocus),
            name: NSWindow.didResignKeyNotification,
            object: window
        )
        for number in [SIGINT, SIGTERM] {
            signal(number, SIG_IGN)
            let source = DispatchSource.makeSignalSource(signal: number, queue: .main)
            source.setEventHandler { [weak self] in self?.finish() }
            source.resume()
            signalSources.append(source)
        }
        if compact {
            window.orderFrontRegardless()
            window.makeKey()
        } else {
            window.makeKeyAndOrderFront(nil)
            NSApp.activate(ignoringOtherApps: true)
        }
        startBridge()
        startTelemetry()
        if !connectivityCommand.isEmpty {
            requestConnectivity("status")
            Timer.scheduledTimer(withTimeInterval: 5, repeats: true) { [weak self] _ in
                self?.requestConnectivity("status")
            }
        }
        jsonLine("keyboard_ui_ready", fields: ["state": "safe_stop", "compact": compact,
                 "windowNumber": window.windowNumber])
    }


    func toggleConnectivity() {
        let fresh = ProcessInfo.processInfo.systemUptime - connectivityReadAt <= 15
        let action = !fresh ? "status" : view.externalState == "ON" ? "off" : view.externalState == "OFF" ? "on" : "status"
        requestConnectivity(action)
    }

    func requestConnectivity(_ action: String) {
        guard !closing, let executable = connectivityCommand.first else { return }
        if let running = connectivityProcess {
            guard action != "status", connectivityAction == "status" else { return }
            if running.isRunning { running.terminate() }
            connectivityProcess = nil
        }
        let task = Process()
        let pipe = Pipe()
        task.executableURL = URL(fileURLWithPath: executable)
        task.arguments = Array(connectivityCommand.dropFirst()) + [action]
        if action != "status" {
            guard let target = connectivityTarget, ["test", "production"].contains(target) else { return }
            task.arguments! += ["--target", target]
        }
        task.standardOutput = pipe
        task.standardError = FileHandle.nullDevice
        task.standardInput = FileHandle.nullDevice
        connectivityProcess = task
        connectivityAction = action
        view.externalBusy = action != "status"
        do { try task.run() } catch {
            connectivityProcess = nil
            view.externalState = "UNKNOWN"
            view.externalBusy = false
            return
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 15) { [weak self, weak task] in
            guard let self = self, let task = task, self.connectivityProcess === task, task.isRunning else { return }
            task.terminate()
        }
        DispatchQueue.global(qos: .utility).async { [weak self] in
            var data = Data()
            while let chunk = try? pipe.fileHandleForReading.read(upToCount: 8192), !chunk.isEmpty {
                if data.count + chunk.count <= 65536 { data.append(chunk) }
                else { if task.isRunning { task.terminate() }; data.removeAll(); break }
            }
            task.waitUntilExit()
            let result = try? JSONSerialization.jsonObject(with: data) as? [String: Any]
            DispatchQueue.main.async {
                guard let self = self, self.connectivityProcess === task else { return }
                self.connectivityProcess = nil
                self.view.externalBusy = false
                if task.terminationStatus == 0,
                   let facts = result?["data"] as? [String: Any],
                   let state = facts["state"] as? String, ["ON", "OFF"].contains(state),
                   let target = facts["target"] as? String, ["test", "production"].contains(target) {
                    self.view.externalState = state
                    self.connectivityTarget = target
                    self.connectivityReadAt = ProcessInfo.processInfo.systemUptime
                    self.view.externalReadAt = self.connectivityReadAt
                } else {
                    self.view.externalState = result?["message"] as? String == "EXTERNAL_LINK_CURRENT_VEHICLE_REQUIRED" ? "NO_VEHICLE" : "UNKNOWN"
                    self.connectivityTarget = nil
                }
                self.view.needsDisplay = true
                self.completeCloseIfReady()
            }
        }
    }

    func requestScene(_ kind: String) {
        guard !closing, view.connected, sceneProcess == nil,
              ["return_to_road","brake","tire"].contains(kind), let executable = sceneCommand.first else { return }
        if let pending = scenePendingKind, pending != kind {
            view.sceneDetail = "Reconcile the previous scene action first."
            view.needsDisplay = true
            return
        }
        let task = Process(), pipe = Pipe()
        task.executableURL = URL(fileURLWithPath: executable)
        task.arguments = Array(sceneCommand.dropFirst()) + (kind == "return_to_road"
            ? ["return-to-road","--target","test"] : ["exercise",kind,"--target","test"])
        task.standardOutput = pipe
        task.standardError = FileHandle.nullDevice
        task.standardInput = FileHandle.nullDevice
        sceneProcess = task
        scenePendingKind = kind
        view.sceneBusy = true
        view.pressed.removeAll()
        view.throttle = 0; view.brake = 1; view.steering = 0
        view.sceneDetail = kind == "return_to_road" ? "Stopping · validating road placement · stationary Manual" : "Real \(kind) maneuver · no model Reset"
        view.needsDisplay = true
        do { try task.run() } catch {
            sceneProcess = nil; scenePendingKind = nil; view.sceneBusy = false
            view.sceneDetail = "Scene action could not start."
            view.needsDisplay = true
            return
        }
        DispatchQueue.main.asyncAfter(deadline:.now()+100) { [weak self, weak task] in
            guard let self = self, let task = task, self.sceneProcess === task, task.isRunning else { return }
            task.terminate() // Controller interlock/lease remains authoritative.
        }
        DispatchQueue.global(qos:.utility).async { [weak self] in
            var data = Data()
            while let chunk = try? pipe.fileHandleForReading.read(upToCount:8192), !chunk.isEmpty {
                if data.count+chunk.count<=65536 { data.append(chunk) }
                else { if task.isRunning { task.terminate() }; data.removeAll(); break }
            }
            task.waitUntilExit()
            let result = try? JSONSerialization.jsonObject(with:data) as? [String:Any]
            DispatchQueue.main.async {
                guard let self = self, self.sceneProcess === task else { return }
                self.sceneProcess = nil; self.view.sceneBusy = false
                let facts = result?["data"] as? [String:Any]
                let state = facts?["state"] as? String
                if let mode = confirmedSceneMode(result, kind: kind) {
                    self.scenePendingKind = nil
                    self.view.setMode(mode.mode, reason: mode.reason)
                    if mode.mode == "manual" {
                        self.view.sceneDetail = "Return to road complete · models and advisory state retained."
                    } else if state == "COMPLETED" {
                        self.view.sceneDetail = "Maneuver complete · check backend and advisory separately."
                    } else {
                        self.view.sceneDetail = "Scene action ended in Safe Stop · no model Reset."
                    }
                } else if let message = scenePreflightMessage(result, kind: kind) {
                    self.scenePendingKind = nil
                    self.view.sceneDetail = message
                } else {
                    self.view.sceneDetail = "Unconfirmed · select the same action to reconcile."
                }
                self.view.needsDisplay = true
                self.completeCloseIfReady()
            }
        }
    }

    func startTelemetry() {
        guard let executable = telemetryCommand.first else { return }
        let task = Process()
        let pipe = Pipe()
        task.executableURL = URL(fileURLWithPath: executable)
        task.arguments = Array(telemetryCommand.dropFirst())
        task.standardInput = FileHandle.nullDevice
        task.standardOutput = pipe
        // Data and unrestricted transport errors must not enter session logs.
        task.standardError = FileHandle.nullDevice
        pipe.fileHandleForReading.readabilityHandler = { [weak self] handle in
            let data = handle.availableData
            guard !data.isEmpty else { return }
            DispatchQueue.main.async { self?.consumeTelemetry(data) }
        }
        task.terminationHandler = { [weak self] task in
            DispatchQueue.main.async {
                guard let self = self, self.telemetryProcess === task else { return }
                self.telemetryOutput?.readabilityHandler = nil
                self.telemetryOutput = nil
                self.telemetryProcess = nil
                self.telemetryView?.disconnected = true
                self.telemetryView?.needsDisplay = true
                self.completeCloseIfReady()
            }
        }
        do {
            try task.run()
            telemetryProcess = task
            telemetryOutput = pipe.fileHandleForReading
        } catch {
            telemetryView?.disconnected = true
            jsonLine("telemetry_display_state", fields: ["state": "DISCONNECTED"])
        }
    }

    func consumeTelemetry(_ data: Data) {
        guard !closing else { return }
        telemetryBuffer.append(data)
        guard telemetryBuffer.count <= displayBufferLimit else {
            telemetryBuffer.removeAll()
            telemetryView?.disconnected = true
            return
        }
        while let newline = telemetryBuffer.firstIndex(of: 10) {
            let line = Data(telemetryBuffer[..<newline])
            telemetryBuffer.removeSubrange(...newline)
            guard line.count <= displayLineLimit,
                  let value = try? JSONSerialization.jsonObject(with: line) as? [String: Any] else { continue }
            telemetryView?.accept(value)
            if view.compact, value["schemaVersion"] as? Int == 1,
               value["source"] as? String == "gateway-viss" {
                let signals = value["signals"] as? [String: String] ?? [:]
                let speed = Double(signals["Vehicle.Speed"] ?? "")
                view.compactSpeed = value["state"] as? String == "LIVE" && speed?.isFinite == true ? speed : nil
                view.compactUpdatedAt = ProcessInfo.processInfo.systemUptime
                view.needsDisplay = true
            }
        }
    }

    func completeCloseIfReady() {
        if closing && process == nil && telemetryProcess == nil && connectivityProcess == nil && sceneProcess == nil {
            jsonLine("keyboard_ui_closed")
            NSApp.terminate(nil)
        }
    }

    func startBridge() {
        let task = Process()
        let inputPipe = Pipe()
        let outputPipe = Pipe()
        task.executableURL = URL(fileURLWithPath: "/bin/zsh")
        task.arguments = ["-lc", command]
        task.standardInput = inputPipe
        task.standardOutput = outputPipe
        task.standardError = FileHandle.standardError
        outputPipe.fileHandleForReading.readabilityHandler = { [weak self] handle in
            let data = handle.availableData
            guard !data.isEmpty, let text = String(data: data, encoding: .utf8) else { return }
            DispatchQueue.main.async { self?.consumeBridgeOutput(text) }
        }
        task.terminationHandler = { [weak self] task in
            DispatchQueue.main.async {
                guard let self = self, self.process === task else { return }
                self.output?.readabilityHandler = nil
                self.process = nil
                self.input = nil
                self.output = nil
                if self.closing {
                    self.completeCloseIfReady()
                } else {
                    self.view.connectionLost()
                    jsonLine("keyboard_ui_paused", fields: ["reason": "connection_lost"])
                }
            }
        }
        do {
            try task.run()
            process = task
            input = inputPipe.fileHandleForWriting
            output = outputPipe.fileHandleForReading
        } catch {
            view.connectionLost()
            jsonLine("keyboard_ui_failed", fields: ["error": error.localizedDescription])
        }
    }

    func consumeBridgeOutput(_ text: String) {
        outputBuffer += text
        while let newline = outputBuffer.firstIndex(of: "\n") {
            let line = String(outputBuffer[..<newline])
            outputBuffer.removeSubrange(...newline)
            guard !line.isEmpty else { continue }
            print(line)
            fflush(stdout)
            guard
                let data = line.data(using: .utf8),
                let value = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                value["source"] as? String == "keyboard_control_bridge",
                let event = value["event"] as? String
            else { continue }
            if event == "bridge_ready" {
                if let modes = value["available_modes"] as? [String] {
                    view.setAvailableModes(modes)
                }
                view.setConnected()
            } else if event == "mode_changed", let mode = value["mode"] as? String {
                view.setMode(mode, reason: value["reason"] as? String ?? "")
            } else if event == "mode_rejected", let mode = value["mode"] as? String {
                view.rejectMode(mode)
            } else if event == "bridge_failed" {
                view.connectionLost()
            }
        }
    }

    @objc func lostFocus() {
        if !closing && view.mode == "manual" && !view.awaitingOperator { selectMode("safe_stop") }
    }

    func writePayload(_ payload: [String: Any]) {
        guard let input = input,
              let data = try? JSONSerialization.data(withJSONObject: payload) else { return }
        do {
            try input.write(contentsOf: data + Data([0x0a]))
        } catch {
            view.connectionLost()
        }
    }

    func selectMode(_ mode: String) {
        guard !closing else { return }
        guard !view.sceneBusy || mode == "safe_stop" else { return }
        if !view.connected {
            // Explicit operator recovery only. Reacquire stopped; never replay
            // the requested driving mode or buffered pedal commands.
            if process == nil {
                outputBuffer = ""
                view.statusDetail = "RECONNECTING — THEN SELECT A DRIVING MODE"
                view.needsDisplay = true
                startBridge()
            }
            return
        }
        view.requestingMode(mode)
        writePayload(["action": "set_mode", "mode": mode])
    }

    func send(_ control: Control) {
        guard view.mode == "manual", !view.sceneBusy,
              let data = try? JSONEncoder().encode(control),
              let value = try? JSONSerialization.jsonObject(with: data) as? [String: Any]
        else { return }
        writePayload(value)
    }

    func finish() {
        if closing { return }
        closing = true
        view.requestingMode("safe_stop")
        writePayload(["action": "exit"])
        telemetryView?.close()
        try? input?.close()
        input = nil
        if let telemetry = telemetryProcess, telemetry.isRunning { telemetry.terminate() }
        if let scene = sceneProcess, scene.isRunning { scene.terminate() }
        completeCloseIfReady()
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        finish()
        return false
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        true
    }
}
