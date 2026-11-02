// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
import AppKit

@main
enum HealthDrivingControlMain {
    static func main() {
        guard (2...5).contains(CommandLine.arguments.count) else {
            fputs("usage: KeyboardControl <bridge-command> [telemetry-argv-json] [connectivity-argv-json] [scene-argv-json]\n", stderr)
            exit(2)
        }
        var telemetryCommand: [String] = []
        if CommandLine.arguments.count >= 3 {
            guard let data = CommandLine.arguments[2].data(using: .utf8),
                  let arguments = try? JSONSerialization.jsonObject(with: data) as? [String],
                  !arguments.isEmpty else { exit(2) }
            telemetryCommand = arguments
        }
        var connectivityCommand: [String] = []
        if CommandLine.arguments.count >= 4 {
            guard let data = CommandLine.arguments[3].data(using: .utf8),
                  let arguments = try? JSONSerialization.jsonObject(with: data) as? [String],
                  !arguments.isEmpty else { exit(2) }
            connectivityCommand = arguments
        }
        var sceneCommand: [String] = []
        if CommandLine.arguments.count == 5 {
            guard let data = CommandLine.arguments[4].data(using:.utf8),
                  let arguments = try? JSONSerialization.jsonObject(with:data) as? [String], !arguments.isEmpty else { exit(2) }
            sceneCommand = arguments
        }
        let application = NSApplication.shared
        let delegate = AppDelegate(command: CommandLine.arguments[1], telemetryCommand: telemetryCommand, connectivityCommand: connectivityCommand, sceneCommand: sceneCommand, compositionFactory: healthDrivingComposition)
        application.delegate = delegate
        application.run()
    }
}
