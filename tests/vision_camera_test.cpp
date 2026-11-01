// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_capture.hpp"
#include <boost/json.hpp>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#if defined(CARLA_EGO_VISION_JPEG_APPLE)
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#endif

using namespace std::chrono_literals;
using namespace carla_ego_runtime;
namespace {
void Check(bool value, const char *code) { if (!value) throw std::runtime_error(code); }
template<typename F> void Eventually(F condition) {
  auto end = std::chrono::steady_clock::now() + 2s;
  while (!condition()) { Check(std::chrono::steady_clock::now() < end, "bounded worker progress"); std::this_thread::sleep_for(1ms); }
}
}
int main() {
  try {
    auto frames = std::make_shared<VisionCameraFrames>("11111111-2222-4333-8444-555555555555");
    Check(!frames->active() && !frames->Latest(0), "disabled until authenticated media opens");
    const auto binding = boost::json::parse(frames->Open(7, 10)).as_object();
    const auto first = frames->epoch();
    Check(binding.at("assignmentGeneration") == 7, "generation bound");
    Check(!frames->Publish(10, 0, 0, "jpeg", first), "assignment frame floor");
    Check(frames->Publish(11, 0, 0, "jpeg", first), "zero simulation time admitted");
    Check(!frames->Publish(11, 1, 1, "jpeg", first), "duplicate rejected");
    Check(!frames->Publish(12, 1, 75000002, "jpeg", first), "sensor/world mismatch rejected");
    Check(!frames->Publish(12, 1, 1, std::string(4194305, 'x'), first), "JPEG size bound");
    Check(!frames->Publish(12, 1, 1, "jpeg", first, std::chrono::steady_clock::now()-2s), "old capture not refreshed by encode");
    frames->Close(); Check(!frames->Latest(0), "disconnect clears pixels");
    frames->Open(8, 20); const auto second = frames->epoch();
    Check(first != second && !frames->Publish(21, 2, 2, "jpeg", first), "old encoder token cannot enter new epoch");

    std::atomic<int> encoded = 0;
    VisionCapture capture(frames, [&](std::string_view raw) { Check(raw.size()==1280*720*4, "raw bound"); ++encoded; return std::string("jpeg"); });
    capture.Image(21, 1.0, std::string(1280*720*4, '\0'));
    std::this_thread::sleep_for(10ms); Check(encoded == 0, "never infer world time from sensor time");
    capture.Snapshot(21, 1.001);
    Eventually([&] { return bool(frames->Latest(20)); });
    const auto meta = boost::json::parse(frames->Latest(20)->metadata).as_object();
    Check(meta.at("simulationTimeNs") == 1001000000 && meta.at("sensorSimulationTimeNs") == 1000000000, "both original clocks preserved");
    capture.Snapshot(1, 0); Check(!frames->active() && !frames->Latest(0), "world reset closes stream");
    capture.Stop();

    frames->Open(9, 0);
    std::promise<void> entered, release; auto gate = release.get_future().share();
    std::atomic<int> calls = 0;
    VisionCapture bounded(frames, [&](std::string_view) {
      if (++calls == 1) { entered.set_value(); gate.wait(); }
      return std::string("jpeg");
    });
    bounded.Snapshot(1, .1); bounded.Image(1, .1, std::string(1280*720*4, '\0'));
    Check(entered.get_future().wait_for(2s)==std::future_status::ready, "worker entered");
    for (int i=2;i<=12;++i) { bounded.Snapshot(i, i*.1); bounded.Image(i, i*.1, std::string(1280*720*4, '\0')); }
    release.set_value();
    Eventually([&] { auto f=frames->Latest(0); return f && f->frame==12; });
    Check(calls==2, "one pending latest frame, no FIFO"); bounded.Stop();
    VisionCameraFrames memory("11111111-2222-4333-8444-555555555555");
    memory.Open(1,0);Check(memory.Publish(1,1,1,"jpeg",memory.epoch()),"first retained frame");
    auto old_write=memory.Latest(0);
    memory.Open(2,1);Check(memory.Publish(2,2,2,"jpeg",memory.epoch()),"second retained frame");
    auto newer_write=memory.Latest(0);
    memory.Open(3,2);Check(!memory.Publish(3,3,3,"jpeg",memory.epoch()),"cancelled old writes count against the two-frame budget");
    old_write.reset();Check(memory.Publish(3,3,3,"jpeg",memory.epoch()),"released write frees the budget");
#if defined(CARLA_EGO_VISION_JPEG_APPLE)
    // Decoder round trip is an offline codec unit test, not CARLA/UI use.
    std::string pixels(1280*720*4, '\0');
    for (int y=0;y<720;++y) for (int x=0;x<1280;++x) {
      const int i=(y*1280+x)*4;
      pixels[i+(y<360?2:0)]=static_cast<char>(255); pixels[i+3]=static_cast<char>(255);
    }
    const auto jpeg = EncodeVisionJpeg(pixels);
    Check(jpeg.starts_with("\xff\xd8") && jpeg.ends_with("\xff\xd9"), "valid JPEG container");
    auto data=CFDataCreate(nullptr,reinterpret_cast<const UInt8 *>(jpeg.data()),jpeg.size());
    auto source=CGImageSourceCreateWithData(data,nullptr); auto image=CGImageSourceCreateImageAtIndex(source,0,nullptr);
    Check(image && CGImageGetWidth(image)==1280 && CGImageGetHeight(image)==720,"fixed dimensions");
    std::string decoded(1280*720*4,'\0'); auto color=CGColorSpaceCreateDeviceRGB();
    auto context=CGBitmapContextCreate(decoded.data(),1280,720,8,1280*4,color,
      static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Little)|static_cast<CGBitmapInfo>(kCGImageAlphaNoneSkipFirst));
    CGContextDrawImage(context,CGRectMake(0,0,1280,720),image);
    Check(static_cast<unsigned char>(decoded[2])>240 && static_cast<unsigned char>(decoded[0])<15,
      "top row remains red, BGRA order/orientation unchanged");
    const auto bottom=(719*1280)*4;
    Check(static_cast<unsigned char>(decoded[bottom])>240 && static_cast<unsigned char>(decoded[bottom+2])<15,"bottom row remains blue");
    CGContextRelease(context); CGColorSpaceRelease(color); CGImageRelease(image); CFRelease(source); CFRelease(data);
#endif
    std::cout << "Vision frame bounds, clock matching, epoch/queue/reset and JPEG codec: PASS\n";
    return 0;
  } catch(const std::exception &error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
