"""Bounded real JPEG pull/decode regression; bitmap fixture, no live VM/UI."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]


class NativeVisionMemoryTests(unittest.TestCase):
    @unittest.skipUnless(sys.platform=='darwin' and shutil.which('xcrun'),'macOS Swift required')
    def test_actual_reader_releases_large_jpeg_temporaries_per_sample(self):
        source=(ROOT/'tools/native/VisionDisplay.swift').read_text().split('final class VisionDisplayPanel')[0]
        body=r'''
import Darwin
signal(SIGPIPE,SIG_IGN)
let root=URL(fileURLWithPath:CommandLine.arguments[1])
let context=CGContext(data:nil,width:1280,height:720,bitsPerComponent:8,bytesPerRow:0,space:CGColorSpaceCreateDeviceRGB(),bitmapInfo:CGImageAlphaInfo.noneSkipLast.rawValue)!
var seed:UInt32=1;let pixels=context.data!.assumingMemoryBound(to:UInt8.self)
for i in 0..<context.bytesPerRow*context.height {seed=seed &* 1664525 &+ 1013904223;pixels[i]=UInt8(truncatingIfNeeded:seed>>24)}
let bytes=NSMutableData();let dst=CGImageDestinationCreateWithData(bytes,"public.jpeg" as CFString,1,nil)!
CGImageDestinationAddImage(dst,context.makeImage()!,[kCGImageDestinationLossyCompressionQuality:0.75] as CFDictionary);precondition(CGImageDestinationFinalize(dst))
let jpeg=bytes as Data;precondition(jpeg.count>300000 && jpeg.count<=1048576)
let digest=SHA256.hash(data:jpeg).map{String(format:"%02x",$0)}.joined();let sid="00000000-0000-4000-8000-000000000001"
let value:[String:Any]=["schemaVersion":1,"kind":"native-vision-display","sourceId":sid,"state":"AVAILABLE","reason":"CURRENT","captureAgeMs":100,
 "frame":["frame":2,"simulationTimeNs":200000000,"sensorSimulationTimeNs":200000000,"sha256":digest],
 "image":["encoding":"JPEG","width":1280,"height":720,"bytes":jpeg.count,"sha256":digest,"base64":jpeg.base64EncodedString()],
 "visualization":["pathValid":true,"path":[[10,20],[30,40]],"detectionsValid":true,"detections":[]],"serviceVersions":["perception":"0.1.1","assessment":"0.1.1"]]
try! JSONSerialization.data(withJSONObject:value).write(to:root.appendingPathComponent("packet.json"))
func rss()->UInt64 {
 var info=mach_task_basic_info();var count=mach_msg_type_number_t(MemoryLayout<mach_task_basic_info>.size/MemoryLayout<natural_t>.size)
 let result=withUnsafeMutablePointer(to:&info){p in p.withMemoryRebound(to:integer_t.self,capacity:Int(count)){task_info(mach_task_self_,task_flavor_t(MACH_TASK_BASIC_INFO),$0,&count)}}
 precondition(result==KERN_SUCCESS);return UInt64(info.resident_size)
}
var received=0;var baseline:UInt64=0;var peak:UInt64=0
let feed=VisionFrameFeed(command:COMMAND,source:sid){p,_ in if p?.image != nil {received+=1}}
let until=Date().addingTimeInterval(40)
while received<150 && Date()<until {
 autoreleasepool {RunLoop.current.run(until:Date().addingTimeInterval(0.01))}
 let current=rss();if baseline==0 && received>=5 {baseline=current};peak=max(peak,current)
 if baseline>0 && current>baseline+96*1024*1024 {break}
}
feed.close();precondition(received>=150,"REAL_JPEG_PULL_COVERAGE_MISSING")
precondition(peak-baseline<96*1024*1024,"JPEG_TEMPORARIES_ACCUMULATE")
print("PASS real large JPEG samples, bounded autorelease lifetime and memory")
'''
        with tempfile.TemporaryDirectory(prefix='vision-memory-unit-') as name:
            root=Path(name);child=root/'feed.py'
            child.write_text('import sys\np=open(sys.argv[1],"rb").read()+b"\\n"\nfor line in sys.stdin:\n assert line=="next\\n"\n sys.stdout.buffer.write(p);sys.stdout.buffer.flush()\n')
            command=[sys.executable,'-I','-B',str(child),str(root/'packet.json')]
            main=root/'main.swift';main.write_text(source+body.replace('COMMAND',json.dumps(command)))
            result=subprocess.run(['xcrun','swiftc','-O','-module-cache-path',str(root/'cache'),str(main),'-o',str(root/'unit'),'-framework','AppKit'],capture_output=True,text=True,timeout=90)
            self.assertEqual(result.returncode,0,result.stderr)
            result=subprocess.run([str(root/'unit'),str(root)],capture_output=True,text=True,timeout=50)
            self.assertEqual(result.returncode,0,result.stderr);self.assertIn('PASS real large JPEG',result.stdout)


if __name__=='__main__':unittest.main()
