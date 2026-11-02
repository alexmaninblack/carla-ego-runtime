// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
import AppKit

final class TelemetryView: NSView, DrivingDisplayPanel {
    var sample: [String: Any] = [:]
    var receivedAt: TimeInterval = 0
    var disconnected = false
    private let tabs = NSSegmentedControl()
    private var selectedPage = 0
    var onPageSelected: (() -> Void)?
    private var lastState = ""
    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { false }

    override init(frame: NSRect) {
        super.init(frame: frame)
        tabs.segmentCount = 3
        for (index, title) in ["Dashboard", "Vehicle", "Data"].enumerated() {
            tabs.setLabel(title, forSegment: index)
        }
        tabs.selectedSegment = 0
        tabs.trackingMode = .selectOne
        tabs.segmentStyle = .rounded
        tabs.appearance = NSAppearance(named: .darkAqua)
        tabs.font = NSFont.systemFont(ofSize: 14, weight: .medium)
        tabs.target = self
        tabs.action = #selector(selectPage(_:))
        tabs.setAccessibilityLabel("Telemetry sections")
        addSubview(tabs)
        layoutTabs()
    }
    required init?(coder: NSCoder) { fatalError("Not supported") }
    private func layoutTabs() {
        let width = max(0, bounds.width - 40)
        tabs.frame = NSRect(x: 20, y: 50, width: width, height: 36)
        for index in 0..<3 { tabs.setWidth(max(0, (width - 6) / 3), forSegment: index) }
    }
    @objc private func selectPage(_ sender: NSSegmentedControl) {
        selectedPage = sender.selectedSegment
        needsDisplay = true
        // Keep driving shortcuts with the controller after changing a display tab.
        onPageSelected?()
    }

    var dataState: String {
        if disconnected { return "DISCONNECTED" }
        if receivedAt == 0 { return "WAITING" }
        if ProcessInfo.processInfo.systemUptime - receivedAt > 5 { return "STALE" }
        return sample["state"] as? String ?? "WAITING"
    }
    override func setFrameSize(_ size: NSSize) {
        super.setFrameSize(size)
        setBoundsSize(size)
        layoutTabs()
    }
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            guard let self = self else { return }
            let state = self.dataState
            if state != self.lastState {
                self.lastState = state
                jsonLine("telemetry_display_state", fields: ["state": state])
            }
            self.needsDisplay = true
        }
    }
    func accept(_ value: [String: Any]) {
        guard value["schemaVersion"] as? Int == 1,
              value["source"] as? String == "gateway-viss",
              let state = value["state"] as? String,
              ["WAITING", "LIVE", "STALE", "DISCONNECTED"].contains(state),
              let signals = value["signals"] as? [String: String], signals.count <= 128
        else { return }
        sample = value
        receivedAt = ProcessInfo.processInfo.systemUptime
        disconnected = state == "DISCONNECTED"
        needsDisplay = true
    }
    private func text(_ value: String, _ x: CGFloat, _ y: CGFloat, _ size: CGFloat = 16,
                      _ color: NSColor = .white, width: CGFloat = 550, bold: Bool = false,
                      alignment: NSTextAlignment = .left) {
        let paragraph = NSMutableParagraphStyle()
        paragraph.lineBreakMode = .byTruncatingTail
        paragraph.alignment = alignment
        value.draw(in: NSRect(x: x, y: y, width: width, height: size * 1.6),
                   withAttributes: [.font: bold ? NSFont.boldSystemFont(ofSize: size) : NSFont.monospacedDigitSystemFont(ofSize: size, weight: .regular),
                                    .foregroundColor: color, .paragraphStyle: paragraph])
    }
    private func value(_ path: String, _ precision: Int = 1) -> String {
        guard let raw = (sample["signals"] as? [String: String])?["Vehicle." + path],
              let number = Double(raw), number.isFinite else { return "—" }
        return String(format: "%.*f", precision, number)
    }
    private var motionText: String {
        guard dataState == "LIVE" else { return "NO FRESH DATA" }
        let signals = sample["signals"] as? [String: String] ?? [:]
        guard let raw = signals["Vehicle.Speed"], let speed = Double(raw), speed.isFinite,
              signals["Vehicle.CarlaSimulation.Reset.InProgress"] != "true",
              signals["Vehicle.CarlaSimulation.Reset.Discontinuity"] != "true"
        else { return "MOTION UNKNOWN" }
        // Physical movement only; no update permission or platform state is inferred.
        if abs(speed) <= 0.3 { return "STOPPED" }
        return signals["Vehicle.CarlaSimulation.Control.ActiveMode"] == "SAFE_STOP"
            ? "STOPPING" : "MOVING"
    }
    private func pedal(_ title: String, _ path: String, _ y: CGFloat, _ color: NSColor) {
        let signals = sample["signals"] as? [String: String] ?? [:]
        let raw = Double(signals["Vehicle." + path] ?? "")
        let ink: NSColor = dataState == "LIVE" ? .white : .gray
        text(title, 20, y, 15, .lightGray, width: 110)
        let track = NSRect(x: 132, y: y + 6, width: max(0, bounds.width - 210), height: 10)
        NSColor(calibratedWhite: 0.24, alpha: 1).setFill()
        NSBezierPath(roundedRect: track, xRadius: 5, yRadius: 5).fill()
        if let raw = raw, raw.isFinite {
            (dataState == "LIVE" ? color : NSColor.gray).setFill()
            NSBezierPath(roundedRect: NSRect(x: track.minX, y: track.minY,
                width: track.width * CGFloat(min(100, max(0, raw))) / 100, height: track.height), xRadius: 5, yRadius: 5).fill()
        }
        let amount = value(path, 0)
        text(amount == "—" ? amount : amount + "%", bounds.width - 70, y, 16, ink, width: 50, alignment: .right)
    }
    private func separator(_ y: CGFloat) {
        NSColor(calibratedWhite: 0.23, alpha: 1).setFill()
        NSRect(x: 20, y: y, width: max(0, bounds.width - 40), height: 1).fill()
    }
    private func metric(_ title: String, _ amount: String, _ index: Int, _ ink: NSColor) {
        let width = (bounds.width - 64) / 3
        let x = 20 + CGFloat(index) * (width + 12)
        text(title, x, 170, 14, .lightGray, width: width)
        text(amount, x, 196, 20, ink, width: width, bold: true)
    }
    private func dataRow(_ title: String, _ amount: String, _ y: CGFloat, _ ink: NSColor) {
        text(title, 20, y, 14, .lightGray, width: 142)
        text(amount, 166, y, 15, ink, width: bounds.width - 186, alignment: .right)
    }
    private func advisory(_ team: String) -> String {
        // Read only the existing dashboard contract. No Cloud/VM read and no
        // backend-synthetic result may turn into a vehicle advisory.
        guard dataState == "LIVE", let raw = (sample["advisory"] as? [String: String])?[team] else { return "Unavailable" }
        return ["NOT_AVAILABLE": "Not available", "WAITING_FOR_SERVICE": "Waiting for service",
                "MONITORING": "Monitoring", "UNAVAILABLE": "Unavailable", "NONE": "None",
                "EXPIRED": "Expired",
                "INSPECTION_RECOMMENDED": "Inspection recommended",
                "TIRE_INSPECTION_RECOMMENDED": "Inspection recommended",
                "TIRE_REPLACEMENT_RECOMMENDED": "Replacement recommended"][raw] ?? "Unavailable"
    }
    private func advisoryColor(_ team: String) -> NSColor {
        guard dataState == "LIVE" else { return .lightGray }
        let state = (sample["advisory"] as? [String: String])?[team] ?? "UNAVAILABLE"
        if state == "MONITORING" { return .systemCyan }
        if state == "NOT_AVAILABLE" || state == "WAITING_FOR_SERVICE" { return .lightGray }
        return .systemOrange
    }
    private func drawVehicle(_ ink: NSColor) {
        let steering = value("Chassis.Axle.Row1.SteeringAngle")
        let rpm = value("Powertrain.CombustionEngine.Speed", 0)
        metric("Steering", steering == "—" ? steering : steering + "°", 0, ink)
        metric("Gear", value("Powertrain.Transmission.CurrentGear", 0), 1, ink)
        metric("Engine", rpm == "—" ? rpm : rpm + " RPM", 2, ink)
        text("Wheel speed", 20, 234, 15, .white, width: 180)
        text("km/h", bounds.width - 90, 234, 14, .lightGray, width: 70, alignment: .right)
        let area = NSRect(x: 20, y: 264, width: bounds.width - 40, height: max(140, bounds.height - 284))
        NSColor(calibratedRed: 0.105, green: 0.15, blue: 0.195, alpha: 1).setFill()
        NSBezierPath(roundedRect: area, xRadius: 12, yRadius: 12).fill()
        let car = NSRect(x: area.midX - 41, y: area.minY + 12, width: 82, height: area.height - 24)
        let line = NSColor(calibratedRed: 0.27, green: 0.35, blue: 0.42, alpha: 1)
        line.setStroke()
        let outline = NSBezierPath(roundedRect: car, xRadius: 20, yRadius: 20)
        outline.lineWidth = 2
        outline.stroke()
        line.setFill()
        NSBezierPath(roundedRect: NSRect(x: car.minX + 14, y: car.minY + 14, width: 54, height: 23), xRadius: 6, yRadius: 6).fill()
        NSBezierPath(roundedRect: NSRect(x: car.minX + 14, y: car.maxY - 27, width: 54, height: 11), xRadius: 3, yRadius: 3).fill()
        text("↑", car.minX, car.midY - 12, 20, .lightGray, width: car.width, alignment: .center)
        let column = (area.width - 106) / 2
        let wheels = [("Front left", "Row1.Wheel.Left"), ("Front right", "Row1.Wheel.Right"),
                      ("Rear left", "Row2.Wheel.Left"), ("Rear right", "Row2.Wheel.Right")]
        for (index, wheel) in wheels.enumerated() {
            let x = index % 2 == 0 ? area.minX : area.midX + 53
            let y = area.minY + CGFloat(index / 2) * area.height / 2 + (area.height / 2 - 54) / 2
            text(wheel.0, x, y, 14, .lightGray, width: column, alignment: .center)
            text(value("Chassis.Axle." + wheel.1 + ".Speed"), x, y + 24, 22, ink, width: column, bold: true, alignment: .center)
        }
    }
    private func drawData(_ ink: NSColor) {
        let metrics = sample["metrics"] as? [String: String] ?? [:]
        metric("Simulation", metrics["simulation"] ?? "—", 0, ink)
        metric("Received", metrics["delivery"] ?? "—", 1, ink)
        metric("Latency", metrics["latency"] ?? "—", 2, ink)
        separator(234)
        dataRow("Latitude", value("CurrentLocation.Latitude", 5), 252, ink)
        dataRow("Longitude", value("CurrentLocation.Longitude", 5), 288, ink)
        let exercise = sample["exercise"] as? String ?? "—"
        dataRow("Session", exercise.components(separatedBy: " / ").first ?? "—", 324, ink)
        dataRow("Generation", value("CarlaSimulation.Reset.Generation", 0), 360, ink)
        let updated = (sample["updatedAt"] as? String ?? "—").replacingOccurrences(of: "T", with: " ").replacingOccurrences(of: "Z", with: "")
        dataRow("Last event · UTC", updated, 396, ink)
    }
    override func draw(_ dirtyRect: NSRect) {
        NSColor(calibratedRed: 0.065, green: 0.085, blue: 0.11, alpha: 1).setFill()
        bounds.fill()
        let live = dataState == "LIVE"
        let accent = live ? NSColor.systemGreen : NSColor.systemOrange
        let ink: NSColor = live ? .white : .gray
        text(sample["vehicle"] as? String ?? "Waiting for vehicle", 20, 18, 16, .white, width: bounds.width - 162)
        text(dataState, bounds.width - 142, 18, 14, accent, width: 122, bold: true, alignment: .right)
        text(value("Speed"), 20, 105, 30, ink, width: 120, bold: true)
        text("km/h", 145, 119, 14, .lightGray, width: 60)
        let mode = (sample["signals"] as? [String: String])?["Vehicle.CarlaSimulation.Control.ActiveMode"] ?? "UNKNOWN"
        text(live ? mode.replacingOccurrences(of: "_", with: " ") : "MODE UNKNOWN", 224, 103, 16, ink, width: bounds.width - 244, alignment: .right)
        text(motionText, 224, 128, 14, ink, width: bounds.width - 244, alignment: .right)
        separator(156)
        if selectedPage == 1 {
            drawVehicle(ink)
        } else if selectedPage == 2 {
            drawData(ink)
        } else {
            pedal("Accelerator", "Chassis.Accelerator.PedalPosition", 182, .systemGreen)
            pedal("Brake", "Chassis.Brake.PedalPosition", 222, .systemRed)
            separator(265)
            text("DRIVER ADVISORY", 20, 286, 17, .white, bold: true)
            dataRow("Brake", advisory("brake"), 329, advisoryColor("brake"))
            dataRow("Tire", advisory("tire"), 371, advisoryColor("tire"))
        }
    }
}

final class DrivingWorkspace: NSView {
    let control = ControlView(frame: .zero)
    let telemetry = TelemetryView(frame: .zero)
    override init(frame: NSRect) {
        super.init(frame: frame)
        addSubview(control)
        addSubview(telemetry)
        telemetry.onPageSelected = { [weak self] in
            guard let self = self else { return }
            self.window?.makeFirstResponder(self.control)
        }
        resizeSubviews(withOldSize: .zero)
    }
    required init?(coder: NSCoder) { fatalError("Not supported") }
    override func resizeSubviews(withOldSize oldSize: NSSize) {
        layoutDrivingPanels(control: control, display: telemetry, bounds: bounds)
    }
}

func healthDrivingComposition(_ frame: NSRect) -> DrivingComposition {
    let workspace = DrivingWorkspace(frame: frame)
    return DrivingComposition(content: workspace, control: workspace.control, display: workspace.telemetry)
}
