"""Bitmap-only bounded native font regression, no windows or live runtime."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]


class VisionTextTests(unittest.TestCase):
    @unittest.skipUnless(sys.platform=='darwin' and shutil.which('xcrun'),'macOS Swift required')
    def test_real_fixed_font_renderer_is_bounded_and_rejects_bad_inputs(self):
        source=(ROOT/'tools/native/VisionDisplay.swift').read_text()
        renderer=source[source.index('final class VisionTextRenderer'):source.index('final class VisionCameraView')]
        body=r'''
let c=CGContext(data:nil,width:640,height:100,bitsPerComponent:8,bytesPerRow:0,
 space:CGColorSpaceCreateDeviceRGB(),bitmapInfo:CGImageAlphaInfo.premultipliedLast.rawValue)!
let r=VisionTextRenderer(),rect=CGRect(x:0,y:0,width:640,height:100),white=CGColor(gray:1,alpha:1)
func draw(_ value:String,_ slot:Int=0,_ size:Int=16,_ bounds:CGRect?=nil,_ context:CGContext?=c) {
 r.draw(value,slot:slot,in:bounds ?? rect,size:size,color:white,context:context)
}
draw("bad",-1);draw("bad",8);draw("bad",0,99);draw(String(repeating:"x",count:257))
draw("bad",0,16,CGRect(x:0,y:0,width:-1,height:100));draw("bad",0,16,nil,nil)
assert(r.cachedLineCount==0)
for i in 0..<100000 {
 autoreleasepool {draw(i%2==0 ? "VISION CAMERA" : "VEHICLE SIGNALS",0);draw("Frame \(i) · matched result",1,12);draw("Age \(i%1000) ms",2,12)}
}
for i in 0..<8 {draw("slot \(i)",i,14)}
assert(r.cachedLineCount==8)
let data=c.data!.assumingMemoryBound(to:UInt8.self)
assert((0..<c.bytesPerRow*c.height).contains{data[$0] != 0})
assert(c.makeImage() != nil)
print("PASS fixed CTFont text, 300000 draws, bounded eight slots and invalid inputs")
'''
        with tempfile.TemporaryDirectory(prefix='vision-font-unit-') as name:
            root=Path(name);main=root/'main.swift'
            main.write_text('import AppKit\nimport CoreText\n'+renderer+body)
            built=subprocess.run(['xcrun','swiftc','-O','-module-cache-path',str(root/'cache'),str(main),'-o',str(root/'unit'),'-framework','AppKit'],capture_output=True,text=True,timeout=90)
            self.assertEqual(built.returncode,0,built.stderr)
            done=subprocess.run([str(root/'unit')],capture_output=True,text=True,timeout=30)
            self.assertEqual(done.returncode,0,done.stderr);self.assertIn('PASS fixed CTFont',done.stdout)


if __name__=='__main__':unittest.main()
