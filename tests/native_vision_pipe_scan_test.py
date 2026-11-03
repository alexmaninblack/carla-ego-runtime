# SPDX-FileCopyrightText: 2026 maninblack
# SPDX-License-Identifier: MIT
"""Actual bounded native reader/producer; synthetic pixels, no VM or UI."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(sys.platform == 'darwin' and shutil.which('xcrun'), 'macOS Swift required')
class NativeVisionPipeScanTests(unittest.TestCase):
    def test_maximum_legal_jpeg_crosses_actual_unchanged_write_guard_without_recovery(self):
        source = (ROOT / 'tools/native/VisionDisplay.swift').read_text().split('final class VisionDisplayPanel')[0]
        body = r'''
import Darwin
signal(SIGPIPE,SIG_IGN)
let root=URL(fileURLWithPath:CommandLine.arguments[1]),sid="00000000-0000-4000-8000-000000000001"
let context=CGContext(data:nil,width:1280,height:720,bitsPerComponent:8,bytesPerRow:0,space:CGColorSpaceCreateDeviceRGB(),bitmapInfo:CGImageAlphaInfo.noneSkipLast.rawValue)!
context.setFillColor(NSColor.gray.cgColor);context.fill(CGRect(x:0,y:0,width:1280,height:720))
let bytes=NSMutableData();let dst=CGImageDestinationCreateWithData(bytes,"public.jpeg" as CFString,1,nil)!
CGImageDestinationAddImage(dst,context.makeImage()!,nil);precondition(CGImageDestinationFinalize(dst))
var jpeg=bytes as Data
// Valid JPEG trailing padding exercises the full admitted byte bound without
// changing image dimensions or creating a real camera/pixel fixture.
jpeg.append(Data(repeating:0,count:1048576-jpeg.count))
let digest=SHA256.hash(data:jpeg).map{String(format:"%02x",$0)}.joined()
let packet:[String:Any]=["schemaVersion":1,"kind":"native-vision-display","sourceId":sid,"state":"AVAILABLE","reason":"CURRENT","captureAgeMs":100,
 "frame":["frame":2,"simulationTimeNs":200000000,"sensorSimulationTimeNs":200000000,"sha256":digest],
 "image":["encoding":"JPEG","width":1280,"height":720,"bytes":jpeg.count,"sha256":digest,"base64":jpeg.base64EncodedString()],
 "visualization":["pathValid":true,"path":[[10,20],[30,40]],"detectionsValid":true,"detections":[]],"serviceVersions":["perception":"0.1.1","assessment":"0.1.1"]]
try! JSONSerialization.data(withJSONObject:packet).write(to:root.appendingPathComponent("packet.json"))
var fresh=0,ended=false
let feed=VisionFrameFeed(command:COMMAND,source:sid,ended:{_ in ended=true}){p,at in
 if let p=p,let age=p.ageMS,p.image != nil,age+(ProcessInfo.processInfo.systemUptime-at)*1000<=1000 {fresh+=1}
}
let end=Date().addingTimeInterval(6)
while fresh<20 && !ended && Date()<end {autoreleasepool{RunLoop.current.run(until:Date().addingTimeInterval(0.005))}}
feed.close();RunLoop.current.run(until:Date().addingTimeInterval(0.3))
precondition(fresh==20 && !ended,"MAXIMUM_LEGAL_PACKET_STALL")
print("PASS 20 maximum JPEG packets, unchanged actual write guard, no recovery")
'''
        with tempfile.TemporaryDirectory(prefix='vision-scan-unit-') as name:
            root = Path(name)
            child = '''import importlib.util,json,sys
from pathlib import Path
spec=importlib.util.spec_from_file_location('feed',sys.argv[1]);f=importlib.util.module_from_spec(spec);spec.loader.exec_module(f)
value=json.loads(Path(sys.argv[2]).read_bytes());f.read=lambda *_:dict(value)
assert f.WRITE_BUDGET==.1
sys.argv=['feed','--socket','/nonexistent-unit/s','--source-id',value['sourceId'],'--pull']
raise SystemExit(f.entry())
'''
            (root / 'feed.py').write_text(child)
            command = [sys.executable, '-I', '-B', str(root / 'feed.py'), str(ROOT / 'tools/native_vision_feed.py'), str(root / 'packet.json')]
            (root / 'main.swift').write_text(source + body.replace('COMMAND', json.dumps(command)))
            compiled = subprocess.run(['xcrun', 'swiftc', '-O', '-module-cache-path', str(root / 'cache'), str(root / 'main.swift'), '-o', str(root / 'unit'), '-framework', 'AppKit'], capture_output=True, text=True, timeout=90)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            result = subprocess.run([str(root / 'unit'), str(root)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertNotIn('VISION_FEED_FAILURE', result.stderr)
            self.assertNotIn('VISION_FEED_RECOVERY', result.stderr)
            self.assertIn('PASS 20 maximum JPEG packets', result.stdout)

    def test_incremental_framing_preserves_terminal_newline_and_rejects_trailing_bytes(self):
        source = (ROOT / 'tools/native/VisionDisplay.swift').read_text().split('final class VisionDisplayPanel')[0]
        body = r'''
import Darwin
signal(SIGPIPE,SIG_IGN)
for mode in ["fragmented","trailing","double"] {
 var received=0,ended=false
 let feed=VisionFrameFeed(command:COMMAND+[mode],source:"00000000-0000-4000-8000-000000000001",ended:{_ in ended=true}){p,_ in if p != nil {received+=1}}
 let until=Date().addingTimeInterval(2)
 while received<2 && !ended && Date()<until {autoreleasepool{RunLoop.current.run(until:Date().addingTimeInterval(0.005))}}
 if mode=="fragmented" {precondition(received>=2 && !ended)}
 else {precondition(received==0 && ended,"INVALID_FRAMING_ACCEPTED")}
 feed.close();RunLoop.current.run(until:Date().addingTimeInterval(0.1))
}
print("PASS fragmented terminal newline and strict trailing/duplicate newline denial")
'''
        with tempfile.TemporaryDirectory(prefix='vision-framing-unit-') as name:
            root = Path(name)
            child = r'''import json,os,sys,time
p=(json.dumps(dict(schemaVersion=1,kind='native-vision-display',sourceId='00000000-0000-4000-8000-000000000001',state='UNAVAILABLE',reason='UNAVAILABLE',captureAgeMs=None,frame=None,image=None,visualization=None,serviceVersions=None))+'\n').encode()
for line in sys.stdin:
 assert line=='next\n'
 if sys.argv[1]=='fragmented':
  for i in range(0,len(p),17):os.write(1,p[i:i+17]);time.sleep(.001)
 else:os.write(1,p+(b'X' if sys.argv[1]=='trailing' else b'\n'))
'''
            (root / 'feed.py').write_text(child)
            (root / 'main.swift').write_text(source + body.replace('COMMAND', json.dumps([sys.executable, '-I', '-B', str(root / 'feed.py')])))
            compiled = subprocess.run(['xcrun', 'swiftc', '-O', '-module-cache-path', str(root / 'cache'), str(root / 'main.swift'), '-o', str(root / 'unit'), '-framework', 'AppKit'], capture_output=True, text=True, timeout=90)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            result = subprocess.run([str(root / 'unit')], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('PASS fragmented terminal newline', result.stdout)


if __name__ == '__main__':
    unittest.main()
