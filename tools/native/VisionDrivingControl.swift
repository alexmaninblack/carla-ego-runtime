// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
import AppKit
import Darwin

final class VisionDrivingWorkspace: NSView {
    let control = ControlView(frame:.zero)
    let display: VisionDisplayPanel
    init(frame:NSRect,feedCommand:[String],source:String) {
        display = VisionDisplayPanel(frame:.zero,feedCommand:feedCommand,source:source)
        super.init(frame:frame);addSubview(control);addSubview(display)
        display.onPageSelected = { [weak self] in guard let self = self else {return};self.window?.makeFirstResponder(self.control) }
        resizeSubviews(withOldSize:.zero)
    }
    required init?(coder:NSCoder) {fatalError("Not supported")}
    override func resizeSubviews(withOldSize oldSize:NSSize) {layoutDrivingPanels(control:control,display:display,bounds:bounds)}
}

@main
enum VisionDrivingControlMain {
    static func main() {
        // Selected by the signed host/runner, never an operator profile picker.
        guard CommandLine.arguments.count == 7 else {exit(2)}
        // Losing the read-only display child must never terminate control.
        signal(SIGPIPE,SIG_IGN)
        func command(_ i:Int) -> [String]? {
            guard let data = CommandLine.arguments[i].data(using:.utf8),let value = try? JSONSerialization.jsonObject(with:data) as? [String],
                  !value.isEmpty,value.allSatisfy({!$0.isEmpty}) else {return nil};return value
        }
        guard let telemetry = command(2),let connectivity = command(3),let display = command(5),
              let source = UUID(uuidString:CommandLine.arguments[6]),source.uuidString.lowercased() == CommandLine.arguments[6],
              CommandLine.arguments[4] == "[]" else {exit(2)}
        // No Brake/Tire scene adapter is linked into the Vision composition.
        let application = NSApplication.shared
        let delegate = AppDelegate(command:CommandLine.arguments[1],telemetryCommand:telemetry,connectivityCommand:connectivity,
            sceneCommand:[],compositionFactory:{frame in
                let workspace = VisionDrivingWorkspace(frame:frame,feedCommand:display,source:source.uuidString.lowercased())
                return DrivingComposition(content:workspace,control:workspace.control,display:workspace.display)
            },windowTitle:"CARLA — Driving Control & Vision",windowIdentifier:"driving.vision.window")
        application.delegate = delegate;application.run()
    }
}
