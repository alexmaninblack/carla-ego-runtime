# SPDX-FileCopyrightText: 2026 maninblack
# SPDX-License-Identifier: MIT
"""Actual native display supervisor, deterministic child faults, no VM/UI."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]


class NativeVisionRecoveryTests(unittest.TestCase):
    @unittest.skipUnless(sys.platform=='darwin' and shutil.which('xcrun'),'macOS Swift required')
    def test_actual_producer_write_timeout_recovers_after_one_transient_reader_pause(self):
        source=(ROOT/'tools/native/VisionDisplay.swift').read_text().split('final class VisionDisplayPanel')[0]
        # Reversible unit-only scheduling fault, never a shipped runtime flag.
        marker='return self.sample(pipe.fileHandleForReading,requested:requested)'
        self.assertEqual(source.count(marker),1)
        source=source.replace(marker,'if pauseFirstRead {pauseFirstRead=false;Thread.sleep(forTimeInterval:0.15)}\n                        '+marker)
        body=r'''
import Darwin
signal(SIGPIPE,SIG_IGN)
var pauseFirstRead=true
let root=URL(fileURLWithPath:CommandLine.arguments[1]),sid="00000000-0000-4000-8000-000000000001"
let context=CGContext(data:nil,width:1280,height:720,bitsPerComponent:8,bytesPerRow:0,space:CGColorSpaceCreateDeviceRGB(),bitmapInfo:CGImageAlphaInfo.noneSkipLast.rawValue)!
var seed:UInt32=1;let pixels=context.data!.assumingMemoryBound(to:UInt8.self)
for i in 0..<context.bytesPerRow*context.height {seed=seed &* 1664525 &+ 1013904223;pixels[i]=UInt8(truncatingIfNeeded:seed>>24)}
let bytes=NSMutableData();let dst=CGImageDestinationCreateWithData(bytes,"public.jpeg" as CFString,1,nil)!
CGImageDestinationAddImage(dst,context.makeImage()!,[kCGImageDestinationLossyCompressionQuality:0.75] as CFDictionary);precondition(CGImageDestinationFinalize(dst))
let jpeg=bytes as Data;precondition(jpeg.count>300000)
let digest=SHA256.hash(data:jpeg).map{String(format:"%02x",$0)}.joined()
let packet:[String:Any]=["schemaVersion":1,"kind":"native-vision-display","sourceId":sid,"state":"AVAILABLE","reason":"CURRENT","captureAgeMs":100,
 "frame":["frame":2,"simulationTimeNs":200000000,"sensorSimulationTimeNs":200000000,"sha256":digest],
 "image":["encoding":"JPEG","width":1280,"height":720,"bytes":jpeg.count,"sha256":digest,"base64":jpeg.base64EncodedString()],
 "visualization":["pathValid":true,"path":[[10,20],[30,40]],"detectionsValid":true,"detections":[]],"serviceVersions":["perception":"0.1.1","assessment":"0.1.1"]]
try! JSONSerialization.data(withJSONObject:packet).write(to:root.appendingPathComponent("packet.json"))
var fresh=0,clears=0
let session=VisionFeedSession(command:COMMAND,source:sid,changed:{_ in}){p,at in
 if let p=p,let age=p.ageMS,p.image != nil,age+(ProcessInfo.processInfo.systemUptime-at)*1000<=1000 {fresh+=1}
 if p==nil {clears+=1}
}
session.start();let end=Date().addingTimeInterval(8)
while fresh<2 && Date()<end {autoreleasepool{RunLoop.current.run(until:Date().addingTimeInterval(0.005))}}
precondition(fresh>=2 && clears>0 && session.budget.attempts==1 && session.phase == .live,"REAL_WRITE_TIMEOUT_RECOVERY_MISSING")
session.close();RunLoop.current.run(until:Date().addingTimeInterval(0.3))
print("PASS actual write guard, partial-packet discard, owner exit and fresh bounded recovery")
'''
        with tempfile.TemporaryDirectory(prefix='vision-real-recovery-') as name:
            root=Path(name)
            child='''import importlib.util,json,sys
from pathlib import Path
spec=importlib.util.spec_from_file_location('feed',sys.argv[1]);f=importlib.util.module_from_spec(spec);spec.loader.exec_module(f)
value=json.loads(Path(sys.argv[2]).read_bytes());f.read=lambda *_:dict(value)
sys.argv=['feed','--socket','/nonexistent-unit/s','--source-id',value['sourceId'],'--pull']
raise SystemExit(f.entry())
'''
            (root/'feed.py').write_text(child)
            command=[sys.executable,'-I','-B',str(root/'feed.py'),str(ROOT/'tools/native_vision_feed.py'),str(root/'packet.json')]
            (root/'main.swift').write_text(source+body.replace('COMMAND',json.dumps(command)))
            compiled=subprocess.run(['xcrun','swiftc','-O','-module-cache-path',str(root/'cache'),str(root/'main.swift'),'-o',str(root/'unit'),'-framework','AppKit'],capture_output=True,text=True,timeout=90)
            self.assertEqual(compiled.returncode,0,compiled.stderr)
            result=subprocess.run([str(root/'unit'),str(root)],capture_output=True,text=True,timeout=12)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertIn('VISION_FEED_FAILURE WRITE_DEADLINE errno=0',result.stderr)
            self.assertIn('VISION_FEED_TRANSFER phase=',result.stderr)
            self.assertIn('VISION_FEED_RECOVERY attempt=1',result.stderr)
            self.assertIn('PASS actual write guard',result.stdout)

    @unittest.skipUnless(sys.platform=='darwin' and shutil.which('xcrun'),'macOS Swift required')
    def test_real_owner_recovers_only_deadline_with_budget_generation_replay_and_close_guards(self):
        source=(ROOT/'tools/native/VisionDisplay.swift').read_text().split('final class VisionDisplayPanel')[0]
        child=r'''import json,os,pathlib,sys,time
root=pathlib.Path(sys.argv[1]);mode=sys.argv[2];state=root/(mode+'.json')
old=json.loads(state.read_bytes()) if state.exists() else {'count':0,'pid':0,'overlap':False}
overlap=False
if old['pid']:
 try:os.kill(old['pid'],0);overlap=True
 except ProcessLookupError:pass
n=old['count']+1;state.write_text(json.dumps(dict(count=n,pid=os.getpid(),overlap=old['overlap'] or overlap)))
base=json.loads((root/'packet.json').read_bytes());reads=0
def deadline():
 print('VISION_FEED_FAILURE WRITE_DEADLINE errno=0',file=sys.stderr,flush=True)
 time.sleep(.05)
 raise SystemExit(1)
for line in sys.stdin:
 assert line=='next\n';reads+=1
 if mode in ('exhaust','cancel') and (mode=='cancel' or n<=4):deadline()
 if mode=='success' and n==1 and reads>1:deadline()
 if mode=='invalid':
  print('{}',flush=True);time.sleep(.05);deadline()
 if mode=='unknown':
  print('VISION_FEED_FAILURE IO errno=32',file=sys.stderr,flush=True);raise SystemExit(1)
 if mode=='unavailable':
  value=dict(schemaVersion=1,kind='native-vision-display',sourceId=base['sourceId'],state='UNAVAILABLE',reason='UNAVAILABLE',captureAgeMs=None,frame=None,image=None,visualization=None,serviceVersions=None)
 else:
  value=json.loads(json.dumps(base));frame=10 if mode=='success' and (n==1 or reads==1) else 11 if mode=='success' else 20
  value['frame'].update(frame=frame,simulationTimeNs=frame*100000000,sensorSimulationTimeNs=frame*100000000)
 print(json.dumps(value,separators=(',',':')),flush=True)
'''
        body=r'''
import Darwin
signal(SIGPIPE,SIG_IGN)
let root=URL(fileURLWithPath:CommandLine.arguments[1]),sid="00000000-0000-4000-8000-000000000001"
let context=CGContext(data:nil,width:1280,height:720,bitsPerComponent:8,bytesPerRow:0,space:CGColorSpaceCreateDeviceRGB(),bitmapInfo:CGImageAlphaInfo.noneSkipLast.rawValue)!
context.setFillColor(NSColor.gray.cgColor);context.fill(CGRect(x:0,y:0,width:1280,height:720))
let bytes=NSMutableData();let dst=CGImageDestinationCreateWithData(bytes,"public.jpeg" as CFString,1,nil)!
CGImageDestinationAddImage(dst,context.makeImage()!,nil);precondition(CGImageDestinationFinalize(dst))
let jpeg=bytes as Data,digest=SHA256.hash(data:jpeg).map{String(format:"%02x",$0)}.joined()
let packet:[String:Any]=["schemaVersion":1,"kind":"native-vision-display","sourceId":sid,"state":"AVAILABLE","reason":"CURRENT","captureAgeMs":100,
 "frame":["frame":10,"simulationTimeNs":1000000000,"sensorSimulationTimeNs":1000000000,"sha256":digest],
 "image":["encoding":"JPEG","width":1280,"height":720,"bytes":jpeg.count,"sha256":digest,"base64":jpeg.base64EncodedString()],
 "visualization":["pathValid":true,"path":[[10,20],[30,40]],"detectionsValid":true,"detections":[]],"serviceVersions":["perception":"0.1.1","assessment":"0.1.1"]]
try! JSONSerialization.data(withJSONObject:packet).write(to:root.appendingPathComponent("packet.json"))
func pump(_ seconds:Double,until done:()->Bool={false}) {
 let end=ProcessInfo.processInfo.systemUptime+seconds
 while !done() && ProcessInfo.processInfo.systemUptime<end {autoreleasepool{RunLoop.current.run(until:Date().addingTimeInterval(0.005))}}
}
func count(_ mode:String)->Int {
 let value=try! JSONSerialization.jsonObject(with:Data(contentsOf:root.appendingPathComponent(mode+".json"))) as! [String:Any]
 precondition(value["overlap"] as? Bool == false,"OVERLAPPING_NATIVE_FEED_OWNERS")
 return value["count"] as! Int
}
var budget=VisionRecoveryBudget();precondition([budget.next(),budget.next(),budget.next()]==[0.5,2,5]);precondition(budget.next()==nil)
budget.reset();precondition(budget.next()==0.5)
for mode in ["success","exhaust","invalid","unknown","unavailable","cancel"] {
 var frames:[UInt64]=[],clears=0,phases:[VisionFeedPhase]=[]
 let session=VisionFeedSession(command:COMMAND+[root.path,mode],source:sid,changed:{phases.append($0)}) {p,_ in
  if let n=p?.frame {frames.append(n)}else if p==nil {clears+=1}
 }
 session.start()
 switch mode {
 case "success":
  pump(5,until:{frames.contains(11)});precondition(frames == [10,11],"RECOVERY_REPLAY_OR_FRESH_FRAME_MISSING")
  precondition(session.budget.attempts==1 && session.phase == .live && count(mode)==2 && clears>0)
 case "exhaust":
  pump(12,until:{session.phase == .exhausted});precondition(session.phase == .exhausted && session.budget.attempts==3 && count(mode)==4)
  pump(0.3);precondition(count(mode)==4,"UNBOUNDED_NATIVE_RETRY")
  session.reconnect();pump(4,until:{frames.contains(20)});precondition(frames.contains(20) && count(mode)==5 && session.budget.attempts==1)
 case "invalid","unknown":
  pump(2,until:{session.phase == .unavailable});precondition(session.phase == .unavailable && session.budget.attempts==0)
  pump(0.7);precondition(count(mode)==1,"NON_RETRIABLE_NATIVE_FEED_RESTARTED")
 case "unavailable":
  pump(0.8);precondition(count(mode)==1 && session.budget.attempts==0 && frames.isEmpty)
 case "cancel":
  pump(2,until:{session.phase == .reconnecting(1)});precondition(session.phase == .reconnecting(1))
  session.close();pump(0.8);precondition(count(mode)==1 && session.phase == .stopped)
 default:preconditionFailure()
 }
 session.close();let before=frames.count;pump(0.3);precondition(frames.count==before && session.phase == .stopped,"LATE_CALLBACK_AFTER_CLOSE")
}
print("PASS real native recovery: exact cause, bounded budget, manual reset, no overlap/replay/late close, unchanged unavailable and protocol denial")
'''
        with tempfile.TemporaryDirectory(prefix='vision-recovery-unit-') as name:
            root=Path(name);(root/'feed.py').write_text(child)
            command=[sys.executable,'-I','-B',str(root/'feed.py')]
            (root/'main.swift').write_text(source+body.replace('COMMAND',json.dumps(command)))
            compiled=subprocess.run(['xcrun','swiftc','-O','-module-cache-path',str(root/'cache'),str(root/'main.swift'),'-o',str(root/'unit'),'-framework','AppKit'],capture_output=True,text=True,timeout=90)
            self.assertEqual(compiled.returncode,0,compiled.stderr)
            result=subprocess.run([str(root/'unit'),str(root)],capture_output=True,text=True,timeout=35)
            self.assertEqual(result.returncode,0,result.stderr);self.assertIn('PASS real native recovery',result.stdout)


if __name__=='__main__':unittest.main()
