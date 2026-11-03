"""Real pull-reader timing unit: producer pacing is not camera capture age."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
OLD='''                    let result:ReadResult = autoreleasepool {
                        let requested = ProcessInfo.processInfo.systemUptime'''
NEW='''                    let requested = ProcessInfo.processInfo.systemUptime
                    let result:ReadResult = autoreleasepool {'''
PACE='''                    let pause = max(0,0.2-(ProcessInfo.processInfo.systemUptime-requested))
                    if pause>0 {Thread.sleep(forTimeInterval:pause)}'''


class NativeVisionPacingTests(unittest.TestCase):
    @unittest.skipUnless(sys.platform=='darwin' and shutil.which('xcrun'),'macOS Swift required')
    def test_request_pacing_preserves_freshness_without_omitting_request_time(self):
        source=(ROOT/'tools/native/VisionDisplay.swift').read_text().split('final class VisionDisplayPanel')[0]
        # Exercise the real corrected source and its exact former timing,
        # without modifying or installing a product binary.
        self.assertIn(NEW,source);self.assertIn(PACE,source)
        after=source
        source=source.replace(NEW,OLD).replace(PACE,'')
        body=r'''
import Darwin
signal(SIGPIPE,SIG_IGN)
let root=URL(fileURLWithPath:CommandLine.arguments[1])
let context=CGContext(data:nil,width:1280,height:720,bitsPerComponent:8,bytesPerRow:0,space:CGColorSpaceCreateDeviceRGB(),bitmapInfo:CGImageAlphaInfo.noneSkipLast.rawValue)!
context.setFillColor(NSColor.gray.cgColor);context.fill(CGRect(x:0,y:0,width:1280,height:720))
let bytes=NSMutableData();let destination=CGImageDestinationCreateWithData(bytes,"public.jpeg" as CFString,1,nil)!
CGImageDestinationAddImage(destination,context.makeImage()!,nil);precondition(CGImageDestinationFinalize(destination))
let jpeg=bytes as Data;let digest=SHA256.hash(data:jpeg).map{String(format:"%02x",$0)}.joined();let sid="00000000-0000-4000-8000-000000000001"
// The producer already includes its 100-ms write allowance: 800 + 100.
let packet:[String:Any]=["schemaVersion":1,"kind":"native-vision-display","sourceId":sid,"state":"AVAILABLE","reason":"CURRENT","captureAgeMs":900,
 "frame":["frame":2,"simulationTimeNs":200000000,"sensorSimulationTimeNs":200000000,"sha256":digest],
 "image":["encoding":"JPEG","width":1280,"height":720,"bytes":jpeg.count,"sha256":digest,"base64":jpeg.base64EncodedString()],
 "visualization":["pathValid":true,"path":[[10,20],[30,40]],"detectionsValid":true,"detections":[]],"serviceVersions":["perception":"0.1.1","assessment":"0.1.1"]]
try! JSONSerialization.data(withJSONObject:packet).write(to:root.appendingPathComponent("packet.json"))
var received=0;var fresh=0;var ages:[Double]=[]
let feed=VisionFrameFeed(command:COMMAND+[CommandLine.arguments[2]],source:sid){p,at in
 guard let p=p,let age=p.ageMS,p.image != nil else {return};received+=1
 let elapsed=(ProcessInfo.processInfo.systemUptime-at)*1000;ages.append(age+elapsed)
 if age+elapsed<=1000 {fresh+=1}
}
let deadline=Date().addingTimeInterval(10)
while received<20 && Date()<deadline {autoreleasepool {RunLoop.current.run(until:Date().addingTimeInterval(0.005))}}
feed.close();precondition(received==20,"REAL_PULL_READER_COVERAGE_MISSING")
print(String(data:try! JSONSerialization.data(withJSONObject:["received":received,"fresh":fresh,"minAgeMs":ages.min()!,"maxAgeMs":ages.max()!]),encoding:.utf8)!)
'''
        with tempfile.TemporaryDirectory(prefix='vision-pacing-unit-') as name:
            root=Path(name);child=root/'feed.py'
            child.write_text('import sys,time\np=open(sys.argv[1],"rb").read()+b"\\n"\ndelay=float(sys.argv[2])\nfor line in sys.stdin:\n assert line=="next\\n"\n began=time.monotonic();time.sleep(delay)\n sys.stdout.buffer.write(p);sys.stdout.buffer.flush()\n time.sleep(max(0,.2-(time.monotonic()-began)))\n')
            command=[sys.executable,'-I','-B',str(child),str(root/'packet.json')]
            observed={}
            for label,code in (('before',source),('after',after)):
                main=root/'main.swift';main.write_text(code+body.replace('COMMAND',json.dumps(command)))
                binary=root/label
                built=subprocess.run(['xcrun','swiftc','-O','-module-cache-path',str(root/'cache'),str(main),'-o',str(binary),'-framework','AppKit'],capture_output=True,text=True,timeout=90)
                self.assertEqual(built.returncode,0,built.stderr)
                run=subprocess.run([str(binary),str(root),'0'],capture_output=True,text=True,timeout=15)
                self.assertEqual(run.returncode,0,run.stderr);observed[label]=json.loads(run.stdout)
            run=subprocess.run([str(root/'after'),str(root),'.2'],capture_output=True,text=True,timeout=15)
            self.assertEqual(run.returncode,0,run.stderr);observed['delayed']=json.loads(run.stdout)
            print(json.dumps(observed),flush=True)
            self.assertLessEqual(observed['before']['fresh'],3)
            self.assertGreaterEqual(observed['after']['fresh'],18)
            self.assertEqual(observed['delayed']['fresh'],0)


if __name__=='__main__':unittest.main()
