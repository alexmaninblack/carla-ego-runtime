// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_capture.hpp"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>

#include <stdexcept>

namespace carla_ego_runtime {
namespace {
template<typename T> class Cf {
public:
  explicit Cf(T value) : value_(value) { if (!value_) throw std::runtime_error("CAMERA_CODEC_UNAVAILABLE"); }
  ~Cf() { CFRelease(value_); }
  operator T() const { return value_; }
private: T value_;
};
}
std::string EncodeVisionJpeg(std::string_view bgra) {
  if (bgra.size() != 1280 * 720 * 4) throw std::invalid_argument("CAMERA_RAW_INVALID");
  // CARLA Color is BGRA, row-major, top-left. Alpha is unused/opaque.
  Cf<CGColorSpaceRef> color(CGColorSpaceCreateDeviceRGB());
  Cf<CGDataProviderRef> provider(CGDataProviderCreateWithData(nullptr, bgra.data(), bgra.size(), nullptr));
  Cf<CGImageRef> image(CGImageCreate(1280, 720, 8, 32, 1280 * 4, color,
      static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Little) | static_cast<CGBitmapInfo>(kCGImageAlphaNoneSkipFirst),
      provider, nullptr, false, kCGRenderingIntentDefault));
  Cf<CFMutableDataRef> data(CFDataCreateMutable(nullptr, 0));
  Cf<CGImageDestinationRef> destination(CGImageDestinationCreateWithData(data, CFSTR("public.jpeg"), 1, nullptr));
  const double quality = 0.85;
  Cf<CFNumberRef> number(CFNumberCreate(nullptr, kCFNumberDoubleType, &quality));
  const void *keys[] = {kCGImageDestinationLossyCompressionQuality};
  const void *values[] = {number};
  Cf<CFDictionaryRef> properties(CFDictionaryCreate(nullptr, keys, values, 1,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
  CGImageDestinationAddImage(destination, image, properties);
  if (!CGImageDestinationFinalize(destination) || CFDataGetLength(data) > 4194304)
    throw std::runtime_error("CAMERA_JPEG_INVALID");
  return {reinterpret_cast<const char *>(CFDataGetBytePtr(data)), static_cast<std::size_t>(CFDataGetLength(data))};
}
} // namespace carla_ego_runtime
