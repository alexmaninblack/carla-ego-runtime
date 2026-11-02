// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include "carla_ego_runtime/vision_exchange.hpp"
#include "carla_ego_runtime/vision_calibration.hpp"

namespace carla_ego_runtime {

inline constexpr auto kVisionCameraPath = "/vision/v1/camera/front.mjpeg";

struct VisionJpegFrame {
  std::uint64_t frame = 0;
  std::string metadata;
  std::string jpeg;
  std::chrono::steady_clock::time_point received;
};

// One latest JPEG plus at most one in-flight network reference: <= 8 MiB.
// Capture/encoding and network I/O never execute in the tick owner's thread.
class VisionCameraFrames {
public:
  explicit VisionCameraFrames(std::string source_id,bool services=false);
  std::string Open(std::uint64_t generation, std::uint64_t minimum_frame);
  void Close();
  bool active() const;
  std::string epoch() const;
  bool Publish(std::uint64_t frame, std::int64_t world_ns,
               std::int64_t sensor_ns, std::string jpeg, std::string_view epoch,
               std::chrono::steady_clock::time_point acquired = std::chrono::steady_clock::now(),std::string calibration={});
  std::shared_ptr<const VisionJpegFrame> Latest(std::uint64_t after) const;
  std::string calibration_id() const;
  std::shared_ptr<VisionExchange> exchange() const { return exchange_; }
  bool services() const { return services_; }
  std::string NativeDisplay() const;
  std::size_t DisplayRetainedBytes() const;

private:
  mutable std::mutex mutex_;
  const std::string source_id_;
  const std::string calibration_id_;
  const std::shared_ptr<VisionExchange> exchange_;
  const bool services_;
  std::string epoch_;
  std::uint64_t last_frame_ = 0;
  std::int64_t last_time_ = -1;
  std::shared_ptr<const VisionJpegFrame> latest_;
  // Cancelled old-session writes also count until their callbacks release.
  std::vector<std::weak_ptr<const VisionJpegFrame>> retained_;
  // Separate host-only presentation cache; never allocated to Camera readers.
  mutable std::deque<VisionJpegFrame> display_;
  mutable std::size_t display_bytes_=0;
  void PruneDisplay(std::chrono::steady_clock::time_point now) const;
};

} // namespace carla_ego_runtime
