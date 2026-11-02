"""Headless native DTO/composition units; no live data, windows or simulator."""
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
import native_ui_sources as composition


class NativeCompositionTests(unittest.TestCase):
    @unittest.skipUnless(sys.platform=='darwin' and shutil.which('xcrun'),'macOS Swift required')
    def test_actual_pull_reader_delivers_short_lines_without_waiting_for_more_bytes(self):
        source=(ROOT/'tools/native/VisionDisplay.swift').read_text().split('final class VisionDisplayPanel')[0]
        with tempfile.TemporaryDirectory(prefix='vision-pull-unit-') as raw:
            root=Path(raw);child=root/'feed.py';main=root/'main.swift'
            packet=dict(schemaVersion=1,kind='native-vision-display',sourceId='00000000-0000-4000-8000-000000000001',
                state='UNAVAILABLE',reason='UNAVAILABLE',captureAgeMs=None,frame=None,image=None,visualization=None,serviceVersions=None)
            child.write_text('import sys,json\nfor line in sys.stdin:\n assert line == "next\\n"\n print('+repr(json.dumps(packet))+',flush=True)\n')
            main.write_text(source+'\nimport Darwin\nsignal(SIGPIPE,SIG_IGN)\nvar received=0\nlet feed=VisionFrameFeed(command:'+json.dumps([sys.executable,str(child)])+',source:"00000000-0000-4000-8000-000000000001"){ packet,_ in if packet != nil {received+=1} }\nlet until=Date().addingTimeInterval(2)\nwhile received<2 && Date()<until {RunLoop.current.run(until:Date().addingTimeInterval(0.02))}\nfeed.close()\nprecondition(received>=2,"PULL_READER_SHORT_LINE_STALL")\nprint("PASS short bounded native samples")\n')
            result=subprocess.run(['xcrun','swiftc','-Onone','-module-cache-path',str(root/'cache'),str(main),'-o',str(root/'unit'),'-framework','AppKit'],capture_output=True,text=True,timeout=90)
            self.assertEqual(result.returncode,0,result.stderr)
            result=subprocess.run([str(root/'unit')],capture_output=True,text=True,timeout=8)
            self.assertEqual(result.returncode,0,result.stderr);self.assertIn('PASS short bounded native samples',result.stdout)

    def test_profiles_share_only_the_control_core(self):
        health=composition.sources(ROOT,'health');vision=composition.sources(ROOT,'vision')
        self.assertEqual(set(health)&set(vision),{ROOT/'tools/native/DrivingCore.swift'})
        self.assertNotIn('DRIVER ADVISORY',composition.text(ROOT,'vision'))
        self.assertIn('DRIVER ADVISORY',composition.text(ROOT,'health'))
        with self.assertRaises(ValueError):composition.sources(ROOT,'auto')

    @unittest.skipUnless(sys.platform=='darwin' and shutil.which('xcrun'),'macOS Swift required')
    def test_actual_decoder_rejects_unmatched_oversized_stale_or_malformed_pixels(self):
        source=(ROOT/'tools/native/VisionDisplay.swift').read_text().split('final class VisionFrameFeed')[0]
        checks=r'''
let sourceID="00000000-0000-4000-8000-000000000001"
let context=CGContext(data:nil,width:1280,height:720,bitsPerComponent:8,bytesPerRow:0,
    space:CGColorSpaceCreateDeviceRGB(),bitmapInfo:CGImageAlphaInfo.noneSkipLast.rawValue)!
let bytes=NSMutableData()
let destination=CGImageDestinationCreateWithData(bytes,"public.jpeg" as CFString,1,nil)!
CGImageDestinationAddImage(destination,context.makeImage()!,[kCGImageDestinationLossyCompressionQuality:0.5] as CFDictionary)
assert(CGImageDestinationFinalize(destination))
let jpeg=bytes as Data
let digest=SHA256.hash(data:jpeg).map{String(format:"%02x",$0)}.joined()
let nilValue=NSNull()
var value:[String:Any]=["schemaVersion":1,"kind":"native-vision-display","sourceId":sourceID,"state":"AVAILABLE","reason":"CURRENT",
 "captureAgeMs":100.0,"frame":["frame":2,"simulationTimeNs":200000000,"sensorSimulationTimeNs":200000000,"sha256":digest],
 "image":["encoding":"JPEG","width":1280,"height":720,"bytes":jpeg.count,"sha256":digest,"base64":jpeg.base64EncodedString()],
 "visualization":["pathValid":true,"path":[[10.0,20.0],[30.0,40.0]],"detectionsValid":true,"detections":[["box":[1.0,2.0,3.0,4.0],"score":0.8,"classId":1]]],
 "serviceVersions":["perception":"0.1.1","assessment":"0.1.1"]]
func encoded(_ object:[String:Any])->Data {try! JSONSerialization.data(withJSONObject:object,options:[.sortedKeys])}
func rejects(_ object:[String:Any]) {assert((try? VisionDisplayPacket.decode(encoded(object),expectedSource:sourceID)) == nil)}
let good=try! VisionDisplayPacket.decode(encoded(value),expectedSource:sourceID)
assert(good.frame == 2 && good.image?.width == 1280 && good.path.count == 2 && good.detections.count == 1)
for (key,item):(String,Any) in [("sourceId","00000000-0000-4000-8000-000000000002"),("captureAgeMs",1001),("schemaVersion",true),("extra",1)] {
 var bad=value;bad[key]=item;rejects(bad)
}
var bad=value;var image=bad["image"] as! [String:Any];image["base64"]=Data("not a JPEG".utf8).base64EncodedString();bad["image"]=image;rejects(bad)
bad=value;image=bad["image"] as! [String:Any];image["width"]=1281;bad["image"]=image;rejects(bad)
bad=value;var visual=bad["visualization"] as! [String:Any];visual["path"]=[[1281.0,0.0]];bad["visualization"]=visual;rejects(bad)
bad=value;visual=bad["visualization"] as! [String:Any];visual["pathValid"]=false;bad["visualization"]=visual;rejects(bad)
let duplicate=Data(("{\"schemaVersion\":1,"+String(data:encoded(value),encoding:.utf8)!.dropFirst()).utf8)
assert((try? VisionDisplayPacket.decode(duplicate,expectedSource:sourceID)) == nil)
let escaped=Data(String(data:encoded(value),encoding:.utf8)!.replacingOccurrences(of:"\"kind\":",with:"\"k\\u0069nd\":").utf8)
assert((try? VisionDisplayPacket.decode(escaped,expectedSource:sourceID)) == nil)
value["state"]="IMAGE_ONLY";value["visualization"]=nilValue;value["serviceVersions"]=nilValue
assert((try! VisionDisplayPacket.decode(encoded(value),expectedSource:sourceID)).path.isEmpty)
let view=VisionCameraView(frame:NSRect(x:0,y:0,width:400,height:300));view.packet=good;view.receivedAt=ProcessInfo.processInfo.systemUptime
assert(view.fresh && abs(view.imageRect.height-225)<0.1)
view.receivedAt-=2;assert(!view.fresh);view.receivedAt=ProcessInfo.processInfo.systemUptime;view.feedLost=true;assert(!view.fresh)
print("PASS strict native pixels, association, bounds, duplicates, freshness and letterbox")
'''
        with tempfile.TemporaryDirectory(prefix='vision-native-unit-') as raw:
            root=Path(raw);main=root/'main.swift';main.write_text(source+checks)
            result=subprocess.run(['xcrun','swiftc','-Onone','-module-cache-path',str(root/'cache'),str(main),'-o',str(root/'unit'),'-framework','AppKit'],capture_output=True,text=True,timeout=90)
            self.assertEqual(result.returncode,0,result.stderr)
            result=subprocess.run([str(root/'unit')],capture_output=True,text=True,timeout=20)
            self.assertEqual(result.returncode,0,result.stderr+result.stdout);self.assertIn('PASS strict native pixels',result.stdout)


if __name__=='__main__':unittest.main()
