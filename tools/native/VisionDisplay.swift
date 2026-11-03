// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
import AppKit
import CryptoKit
import ImageIO
import CoreFoundation
import CoreText

enum VisionDisplayError: Error { case invalid }

struct VisionDetection {
    let box: [Double]
    let score: Double
    let classID: Int
}

// Native-only DTO. No network, Source selection, model execution or control port.
struct VisionDisplayPacket {
    let state: String
    let reason: String
    let frame: UInt64?
    let ageMS: Double?
    let image: CGImage?
    let path: [CGPoint]
    let detections: [VisionDetection]
    let pathValid: Bool
    let detectionsValid: Bool
    let versions: [String: String]?

    static func require(_ ok: Bool) throws { if !ok { throw VisionDisplayError.invalid } }
    static func fields(_ value: Any?, _ wanted: Set<String>) throws -> [String: Any] {
        guard let value = value as? [String: Any], Set(value.keys) == wanted else { throw VisionDisplayError.invalid }
        return value
    }
    static func number(_ value: Any?, _ low: Double, _ high: Double) throws -> Double {
        guard let n = value as? NSNumber, CFGetTypeID(n) != CFBooleanGetTypeID() else { throw VisionDisplayError.invalid }
        let result = n.doubleValue
        try require(result.isFinite && result >= low && result <= high)
        return result
    }
    static func integer(_ value: Any?, _ low: Double = 0, _ high: Double = 9007199254740991) throws -> UInt64 {
        let n = try number(value, low, high); try require(n.rounded() == n); return UInt64(n)
    }
    static func boolean(_ value: Any?) throws -> Bool {
        guard let n = value as? NSNumber, CFGetTypeID(n) == CFBooleanGetTypeID() else { throw VisionDisplayError.invalid }
        return n.boolValue
    }
    static func hash(_ value: Any?) throws -> String {
        guard let value = value as? String, value.range(of: "^[a-f0-9]{64}$", options: .regularExpression) != nil else { throw VisionDisplayError.invalid }
        return value
    }
    static func null(_ value: Any?) -> Bool { value is NSNull }

    static func closedKeys(_ data: Data) throws {
        struct Level { var object: Bool; var key: Bool; var keys: Set<String> = [] }
        let bytes = [UInt8](data); var stack: [Level] = []; var i = 0
        while i < bytes.count {
            let b = bytes[i]; i += 1
            if b == 123 || b == 91 { try require(stack.count < 16); stack.append(Level(object: b == 123, key: b == 123)); continue }
            if b == 125 || b == 93 { if !stack.isEmpty { stack.removeLast() }; continue }
            if b == 44 { if let last = stack.indices.last, stack[last].object { stack[last].key = true }; continue }
            if b != 34 { continue }
            var token: [UInt8] = []; var escaped = false
            while i < bytes.count {
                let b = bytes[i]; i += 1
                if b == 92 { escaped = true; if i < bytes.count { i += 1 } }
                else if b == 34 { break }
                else { token.append(b) }
            }
            if let last = stack.indices.last, stack[last].object && stack[last].key {
                let key = String(decoding: token, as: UTF8.self)
                try require(!escaped && !stack[last].keys.contains(key)); stack[last].keys.insert(key); stack[last].key = false
            }
        }
    }

    static func jpegHeader(_ data: Data) throws {
        let bytes = [UInt8](data)
        try require(bytes.count >= 16 && bytes.count <= 1048576 && bytes[0] == 255 && bytes[1] == 216)
        var i = 2
        while i + 4 <= bytes.count {
            try require(bytes[i] == 255); i += 1
            while i < bytes.count && bytes[i] == 255 { i += 1 }
            try require(i + 3 <= bytes.count)
            let marker = bytes[i]; i += 1
            try require(marker != 0 && marker != 218 && marker != 217)
            let length = Int(bytes[i]) * 256 + Int(bytes[i+1])
            try require(length >= 2 && i + length <= bytes.count)
            if [UInt8(192),193,194].contains(marker) {
                try require(length >= 8 && bytes[i+2] == 8 && Int(bytes[i+3])*256+Int(bytes[i+4]) == 720
                    && Int(bytes[i+5])*256+Int(bytes[i+6]) == 1280 && bytes[i+7] == 3)
                return
            }
            i += length
        }
        throw VisionDisplayError.invalid
    }

    static func decode(_ data: Data, expectedSource: String) throws -> VisionDisplayPacket {
        try require(!data.isEmpty && data.count <= 2097152)
        try closedKeys(data)
        let raw = try JSONSerialization.jsonObject(with: data)
        let o = try fields(raw, ["schemaVersion","kind","sourceId","state","reason","captureAgeMs","frame","image","visualization","serviceVersions"])
        try require(try integer(o["schemaVersion"]) == 1)
        try require(o["kind"] as? String == "native-vision-display" && o["sourceId"] as? String == expectedSource)
        guard let state = o["state"] as? String, ["AVAILABLE","IMAGE_ONLY","UNAVAILABLE"].contains(state),
              let reason = o["reason"] as? String,
              ["CURRENT","SOURCE_NOT_SELECTED","WAITING_FOR_ANALYSIS","RESULT_STALE","FRAME_NOT_RETAINED","DISPLAY_TOO_LARGE","INPUT_UNAVAILABLE","CALIBRATION_UNAVAILABLE","UNAVAILABLE"].contains(reason)
        else { throw VisionDisplayError.invalid }
        if state == "UNAVAILABLE" {
            try require(["captureAgeMs","frame","image","visualization","serviceVersions"].allSatisfy { null(o[$0]) })
            return VisionDisplayPacket(state: state, reason: reason, frame: nil, ageMS: nil, image: nil, path: [], detections: [], pathValid: false, detectionsValid: false, versions: nil)
        }
        let age = try number(o["captureAgeMs"],0,1000)
        let frame = try fields(o["frame"],["frame","simulationTimeNs","sensorSimulationTimeNs","sha256"])
        let n = try integer(frame["frame"]), world = try integer(frame["simulationTimeNs"]), sensor = try integer(frame["sensorSimulationTimeNs"])
        try require(world > sensor ? world-sensor <= 75000000 : sensor-world <= 75000000)
        let digest = try hash(frame["sha256"])
        let image = try fields(o["image"],["encoding","width","height","bytes","sha256","base64"])
        try require(image["encoding"] as? String == "JPEG")
        try require(try integer(image["width"]) == 1280 && integer(image["height"]) == 720)
        let size = try integer(image["bytes"],1,1048576)
        try require(try hash(image["sha256"]) == digest)
        guard let encoded = image["base64"] as? String, encoded.utf8.count <= 1398104,
              let jpeg = Data(base64Encoded: encoded), jpeg.count == Int(size), jpeg.base64EncodedString() == encoded else { throw VisionDisplayError.invalid }
        let actual = SHA256.hash(data: jpeg).map { String(format:"%02x",$0) }.joined()
        try require(actual == digest); try jpegHeader(jpeg)
        guard let source = CGImageSourceCreateWithData(jpeg as CFData,nil), CGImageSourceGetCount(source) == 1,
              let decoded = CGImageSourceCreateImageAtIndex(source,0,[kCGImageSourceShouldCacheImmediately:true] as CFDictionary),
              decoded.width == 1280 && decoded.height == 720 else { throw VisionDisplayError.invalid }
        var path: [CGPoint] = []; var detections: [VisionDetection] = []; var pathValid = false; var detectionsValid = false; var versions: [String:String]?
        if state == "AVAILABLE" {
            let visual = try fields(o["visualization"],["pathValid","path","detectionsValid","detections"])
            pathValid = try boolean(visual["pathValid"]); detectionsValid = try boolean(visual["detectionsValid"])
            guard let points = visual["path"] as? [[Any]], points.count <= 64,
                  let boxes = visual["detections"] as? [[String:Any]], boxes.count <= 128 else { throw VisionDisplayError.invalid }
            try require(pathValid ? !points.isEmpty : points.isEmpty); try require(detectionsValid || boxes.isEmpty)
            for point in points { try require(point.count == 2); path.append(CGPoint(x:try number(point[0],0,1280),y:try number(point[1],0,720))) }
            for box in boxes {
                let row = try fields(box,["box","score","classId"])
                guard let b = row["box"] as? [Any], b.count == 4 else { throw VisionDisplayError.invalid }
                let values = try b.enumerated().map { try number($0.element,0,$0.offset % 2 == 0 ? 1280 : 720) }
                try require(values[0] < values[2] && values[1] < values[3])
                detections.append(VisionDetection(box:values,score:try number(row["score"],0,1),classID:Int(try integer(row["classId"],0,3))))
            }
            let v = try fields(o["serviceVersions"],["perception","assessment"])
            var validated: [String:String] = [:]
            for key in ["perception","assessment"] {
                guard let text = v[key] as? String, text.range(of:"^(0|[1-9][0-9]{0,8})\\.(0|[1-9][0-9]{0,8})\\.(0|[1-9][0-9]{0,8})$",options:.regularExpression) != nil else { throw VisionDisplayError.invalid }
                validated[key] = text
            }
            versions = validated
        } else { try require(null(o["visualization"]) && null(o["serviceVersions"])) }
        return VisionDisplayPacket(state:state,reason:reason,frame:n,ageMS:age,image:decoded,path:path,detections:detections,pathValid:pathValid,detectionsValid:detectionsValid,versions:versions)
    }
}

// Avoid NSFont/NSString's implicit attributed-font conversion during every
// redraw. The retained crash was in that AppKit -> CoreText ApplyFont path,
// drawing the constant panel title. Keep concrete CTFont attributes and a
// fixed number of replacement slots; changing frame/age text cannot grow a
// font/layout cache. This is display-only and has no control connection.
final class VisionTextRenderer {
    private let fonts: [Int: CTFont] = Dictionary(uniqueKeysWithValues:
        [11,12,13,14,16].map { ($0, CTFontCreateWithName("Menlo-Regular" as CFString,CGFloat($0),nil)) })
    private var lines: [Int: (String,Int,CGColor,CTLine)] = [:]
    var cachedLineCount: Int { lines.count }
    func draw(_ value:String,slot:Int,in rect:CGRect,size:Int,color:CGColor,context:CGContext?) {
        guard Thread.isMainThread,(0..<8).contains(slot),value.utf8.count<=256,
              let font=fonts[size],let context=context,rect.width>0,rect.height>0,
              [rect.origin.x,rect.origin.y,rect.width,rect.height].allSatisfy({$0.isFinite}) else {return}
        let line: CTLine
        if let old=lines[slot],old.0==value,old.1==size,old.2==color {line=old.3}
        else {
            let attributes:[CFString:Any]=[kCTFontAttributeName:font,kCTForegroundColorAttributeName:color]
            guard let text=CFAttributedStringCreate(nil,value as CFString,attributes as CFDictionary) else {return}
            line=CTLineCreateWithAttributedString(text);lines[slot]=(value,size,color,line)
        }
        context.saveGState();defer {context.restoreGState()}
        context.clip(to:rect);context.translateBy(x:rect.minX,y:rect.minY+CGFloat(size))
        context.scaleBy(x:1,y:-1);context.textMatrix = .identity;context.textPosition = .zero
        CTLineDraw(line,context)
    }
}

final class VisionCameraView: NSView {
    private let labels = VisionTextRenderer()
    var packet: VisionDisplayPacket?
    var receivedAt: TimeInterval = 0
    var showPath = true
    var showObjects = true
    var feedLost = false
    override var isFlipped: Bool { true }
    override func isAccessibilityElement() -> Bool { true }
    override func accessibilityRole() -> NSAccessibility.Role? { .image }
    override func accessibilityIdentifier() -> String { "vision.camera" }
    override func accessibilityLabel() -> String? { fresh ? packet?.state == "AVAILABLE" ? "Vision camera, original analyzed frame" : "Vision camera image, no matched analysis" : "Vision camera unavailable or stale" }
    var fresh: Bool {
        guard !feedLost, let p = packet, let age = p.ageMS else { return false }
        return p.image != nil && age + (ProcessInfo.processInfo.systemUptime-receivedAt)*1000 <= 1000
    }
    var imageRect: NSRect {
        let scale = min(bounds.width/1280,bounds.height/720)
        return NSRect(x:(bounds.width-1280*scale)/2,y:(bounds.height-720*scale)/2,width:1280*scale,height:720*scale)
    }
    override func draw(_ dirtyRect: NSRect) {
        NSColor(calibratedWhite:0.06,alpha:1).setFill(); bounds.fill()
        guard fresh, let p = packet, let image = p.image else {
            let message = feedLost ? "Camera feed unavailable" : packet?.reason == "WAITING_FOR_ANALYSIS" ? "Waiting for analysis" : "No fresh camera image"
            labels.draw(message,slot:0,in:NSRect(x:12,y:bounds.midY-10,width:bounds.width-24,height:44),size:14,color:NSColor.lightGray.cgColor,context:NSGraphicsContext.current?.cgContext)
            return
        }
        let r = imageRect, scale = r.width/1280
        NSImage(cgImage:image,size:NSSize(width:1280,height:720)).draw(in:r,from:.zero,operation:.sourceOver,fraction:1,respectFlipped:true,hints:nil)
        guard p.state == "AVAILABLE" else { return }
        NSGraphicsContext.saveGraphicsState(); NSBezierPath(rect:r).addClip()
        if showPath && p.pathValid {
            let path = NSBezierPath();path.lineWidth = 2.5
            for (i,p) in p.path.enumerated() { let point = NSPoint(x:r.minX+p.x*scale,y:r.minY+p.y*scale); if i == 0 {path.move(to:point)} else {path.line(to:point)} }
            NSColor(calibratedRed:0.30,green:0.94,blue:0.69,alpha:0.95).setStroke();path.stroke()
        }
        if showObjects && p.detectionsValid {
            NSColor(calibratedRed:1,green:0.78,blue:0.36,alpha:1).setStroke()
            for d in p.detections { let box = NSRect(x:r.minX+d.box[0]*scale,y:r.minY+d.box[1]*scale,width:(d.box[2]-d.box[0])*scale,height:(d.box[3]-d.box[1])*scale);let mark = NSBezierPath(rect:box);mark.lineWidth = 2;mark.stroke() }
        }
        NSGraphicsContext.restoreGraphicsState()
    }
}

// This reader has no write path to the common Driving Control bridge.
final class VisionFrameFeed {
    private var process: Process?
    private var output: FileHandle?
    private var input: FileHandle?
    private var buffer = Data()
    private let queue = DispatchQueue(label:"org.aosedge.vision.display.decode",qos:.userInitiated)
    private let lock = NSLock()
    private var deliveryPending = false
    private var latest: (VisionDisplayPacket?,TimeInterval)?
    private let source: String
    private let accept: (VisionDisplayPacket?,TimeInterval) -> Void
    private var stopped = false
    init(command:[String],source:String,accept:@escaping (VisionDisplayPacket?,TimeInterval)->Void) {
        self.source = source; self.accept = accept
        guard let executable = command.first else { return }
        let task = Process(),pipe = Pipe(),requests = Pipe();task.executableURL = URL(fileURLWithPath:executable);task.arguments = Array(command.dropFirst())
        task.standardInput = requests;task.standardOutput = pipe
        // The fixed feed entry emits only bounded terminal stage/errno codes.
        // Reuse the runner's existing captured stderr, never a new state file.
        task.standardError = FileHandle.standardError
        task.terminationHandler = { task in
            let text="VISION_FEED_CHILD_EXIT status=\(task.terminationStatus) reason=\(task.terminationReason.rawValue)\n"
            try? FileHandle.standardError.write(contentsOf:Data(text.utf8))
        }
        input = requests.fileHandleForWriting
        output = pipe.fileHandleForReading
        do {
            try task.run();process = task
            // One blocking reader, one bounded partial line and one coalesced
            // main-thread delivery. A producer cannot enqueue decode/UI jobs.
            queue.async { [weak self] in
                guard let self = self else {return}
                defer {try? pipe.fileHandleForReading.close()}
                while !self.isStopped {
                    // Pace one read-only sample. Age includes the complete
                    // local request→Gateway→pipe→decode interval, including
                    // scheduler stalls; queued bytes cannot become fresh.
                    // The dispatch work item lives for the whole session.
                    // Drain Foundation/ImageIO temporaries per complete sample,
                    // not only when that hours-long work item finally exits.
                    let requested = ProcessInfo.processInfo.systemUptime
                    let keepReading:Bool = autoreleasepool {
                        do {try requests.fileHandleForWriting.write(contentsOf:Data("next\n".utf8))}
                        catch {self.deliver(nil,at:requested);return false}
                        guard self.sample(pipe.fileHandleForReading,requested:requested) else {
                            self.deliver(nil,at:requested);if let task=self.process,task.isRunning {task.terminate()};return false
                        }
                        return true
                    }
                    if !keepReading {break}
                    // The producer already caps its pull feed at five Hz.
                    // Pace new requests too: waiting for its previous sample's
                    // sleep must not consume the next capture's age budget.
                    // Still include the entire new request/decode interval.
                    let pause = max(0,0.2-(ProcessInfo.processInfo.systemUptime-requested))
                    if pause>0 {Thread.sleep(forTimeInterval:pause)}
                }
            }
        } catch { deliver(nil,at:ProcessInfo.processInfo.systemUptime) }
    }
    private var isStopped: Bool {lock.lock();defer {lock.unlock()};return stopped}
    private func deliver(_ value:VisionDisplayPacket?,at:TimeInterval) {
        lock.lock()
        guard !stopped else {lock.unlock();return}
        latest = (value,at)
        guard !deliveryPending else {lock.unlock();return}
        deliveryPending = true;lock.unlock()
        DispatchQueue.main.async { [weak self] in
            guard let self = self else {return}
            self.lock.lock();let value = self.stopped ? nil : self.latest
            self.latest = nil;self.deliveryPending = false;self.lock.unlock()
            if let value = value {self.accept(value.0,value.1)}
        }
    }
    private func sample(_ stream:FileHandle,requested:TimeInterval) -> Bool {
        buffer.removeAll(keepingCapacity:true)
        while !isStopped {
            // FileHandle.read(upToCount:) can wait for the requested length
            // on a pipe. availableData returns the current bounded pipe chunk,
            // so a complete short reply never waits for the next request.
            let data = stream.availableData
            guard !data.isEmpty else {
                try? FileHandle.standardError.write(contentsOf:Data("VISION_FEED_READER_EOF\n".utf8));return false
            }
            guard buffer.count+data.count <= 2097153 else {
                try? FileHandle.standardError.write(contentsOf:Data("VISION_FEED_READER_LIMIT\n".utf8));return false
            }
            buffer.append(data)
            guard let newline=buffer.firstIndex(of:10) else {continue}
            guard newline==buffer.index(before:buffer.endIndex) else {
                try? FileHandle.standardError.write(contentsOf:Data("VISION_FEED_READER_FRAMING\n".utf8));return false
            }
            let value=try? VisionDisplayPacket.decode(Data(buffer[..<newline]),expectedSource:source)
            deliver(value,at:requested);return true
        }
        return false
    }
    func close() {lock.lock();stopped = true;latest = nil;lock.unlock();try? input?.close();input = nil;if let task = process,task.isRunning {task.terminate()};output = nil}
}

final class VisionDisplayPanel: NSView, DrivingDisplayPanel {
    private let labels = VisionTextRenderer()
    var disconnected = false
    let camera = VisionCameraView()
    let tabs = NSSegmentedControl(labels:["Vision","Telemetry"],trackingMode:.selectOne,target:nil,action:nil)
    let pathButton = NSButton(checkboxWithTitle:"Path",target:nil,action:nil)
    let objectButton = NSButton(checkboxWithTitle:"Objects",target:nil,action:nil)
    var onPageSelected: (() -> Void)?
    private var selected = 0
    private var signals: [String:String] = [:]
    private var signalsAt: TimeInterval = 0
    private var feed: VisionFrameFeed?
    private let feedCommand: [String]
    private let expectedSource: String
    private var started = false
    override var isFlipped: Bool { true }
    init(frame:NSRect,feedCommand:[String],source:String) {
        self.feedCommand = feedCommand;self.expectedSource = source;super.init(frame:frame)
        tabs.selectedSegment = 0;tabs.target = self;tabs.action = #selector(selectTab);tabs.setAccessibilityIdentifier("vision.tabs")
        pathButton.state = .on;objectButton.state = .on
        for (button,id) in [(pathButton,"vision.layer.path"),(objectButton,"vision.layer.objects")] {button.target = self;button.action = #selector(layerChanged);button.setAccessibilityIdentifier(id);addSubview(button)}
        addSubview(tabs);addSubview(camera);layoutPanels()
    }
    required init?(coder:NSCoder) { fatalError("Not supported") }
    override func setFrameSize(_ size:NSSize) { super.setFrameSize(size);layoutPanels() }
    func layoutPanels() {
        let width = max(0,bounds.width-40);tabs.frame = NSRect(x:20,y:48,width:width,height:30)
        camera.frame = NSRect(x:20,y:94,width:width,height:min(width*9/16,max(0,bounds.height-206)))
        pathButton.frame = NSRect(x:20,y:camera.frame.maxY+33,width:90,height:26)
        objectButton.frame = NSRect(x:118,y:camera.frame.maxY+33,width:100,height:26)
    }
    override func viewDidMoveToWindow() {
        guard window != nil,!started else {return};started = true
        feed = VisionFrameFeed(command:feedCommand,source:expectedSource) { [weak self] packet,at in
            self?.camera.packet = packet;self?.camera.receivedAt = at;self?.camera.feedLost = packet == nil;self?.needsDisplay = true;self?.camera.needsDisplay = true
        }
        Timer.scheduledTimer(withTimeInterval:0.1,repeats:true) { [weak self] timer in
            guard let self = self else {timer.invalidate();return};self.camera.needsDisplay = true;self.needsDisplay = true
        }
    }
    @objc func selectTab() {selected = tabs.selectedSegment;camera.isHidden = selected != 0;pathButton.isHidden = selected != 0;objectButton.isHidden = selected != 0;needsDisplay = true;onPageSelected?()}
    @objc func layerChanged() {camera.showPath = pathButton.state == .on;camera.showObjects = objectButton.state == .on;camera.needsDisplay = true;onPageSelected?()}
    func accept(_ value:[String:Any]) {
        guard value["schemaVersion"] as? Int == 1,value["source"] as? String == "gateway-viss",
              let state = value["state"] as? String,["WAITING","LIVE","STALE","DISCONNECTED"].contains(state),
              let signals = value["signals"] as? [String:String],signals.count <= 128 else {return}
        self.signals = signals;signalsAt = ProcessInfo.processInfo.systemUptime;disconnected = state != "LIVE";needsDisplay = true
    }
    func close() {feed?.close();feed = nil;camera.packet = nil;camera.feedLost = true;camera.needsDisplay = true}
    private func text(_ value:String,_ x:CGFloat,_ y:CGFloat,_ size:Int=13,_ color:NSColor = .lightGray,slot:Int) {
        labels.draw(value,slot:slot,in:NSRect(x:x,y:y,width:max(0,bounds.width-x-16),height:38),size:size,color:color.cgColor,context:NSGraphicsContext.current?.cgContext)
    }
    override func draw(_ dirtyRect:NSRect) {
        NSColor(calibratedRed:0.06,green:0.09,blue:0.13,alpha:1).setFill();bounds.fill()
        text(selected == 0 ? "VISION CAMERA" : "VEHICLE SIGNALS",20,18,16,.white,slot:0)
        if selected == 0 {
            let p = camera.packet, fresh = camera.fresh
            text(fresh ? "Frame \(p?.frame.map(String.init) ?? "—") · \(p?.state == "AVAILABLE" ? "matched result" : "image only")" : "No fresh matched result",20,camera.frame.maxY+8,12,slot:1)
            let line = fresh ? "Age \(Int((p?.ageMS ?? 0)+(ProcessInfo.processInfo.systemUptime-camera.receivedAt)*1000)) ms" : "Overlays cleared"
            text(line,20,camera.frame.maxY+70,12,slot:2)
            text("SHADOW ONLY · NO VEHICLE CONTROL",20,bounds.height-35,11,slot:3)
        } else {
            let fresh = !disconnected && ProcessInfo.processInfo.systemUptime-signalsAt <= 5
            for (i,row) in [("Speed · km/h","Vehicle.Speed"),("Accelerator · %","Vehicle.Chassis.Accelerator.PedalPosition"),("Brake · %","Vehicle.Chassis.Brake.PedalPosition"),("Steering · °","Vehicle.Chassis.SteeringWheel.Angle")].enumerated() {
                let raw = Double(signals[row.1] ?? "")
                let value = fresh && raw?.isFinite == true ? String(format:"%.1f",raw!) : "—"
                text(row.0+": "+value,20,110+CGFloat(i)*45,14,slot:4+i)
            }
            text("Read-only vehicle signals",20,bounds.height-35,11,slot:3)
        }
    }
}
