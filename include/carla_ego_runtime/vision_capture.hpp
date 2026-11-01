// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#pragma once

#include "carla_ego_runtime/vision_camera.hpp"

#include <condition_variable>
#include <deque>
#include <functional>
#include <optional>
#include <thread>

namespace carla_ego_runtime {

// One pending raw image; one encoder in flight; 128 real world snapshots.
// No RPC, compression or network operation runs on the tick owner's thread.
class VisionCapture {
public:
  using Encoder = std::function<std::string(std::string_view)>;
  VisionCapture(std::shared_ptr<VisionCameraFrames> frames, Encoder encoder);
  ~VisionCapture();
  VisionCapture(const VisionCapture &) = delete;
  VisionCapture &operator=(const VisionCapture &) = delete;
  void Snapshot(std::uint64_t frame, double simulation_seconds,VisionGroundFrame ground={});
  void Image(std::uint64_t frame, double sensor_seconds, std::string bgra,VisionMatrix4 camera={});
  void Stop();

private:
  struct Raw {
    std::uint64_t frame;
    std::int64_t sensor_ns;
    std::string epoch, bgra;
    std::chrono::steady_clock::time_point acquired;
    VisionMatrix4 camera;
  };
  void Work();
  std::shared_ptr<VisionCameraFrames> frames_;
  Encoder encoder_;
  std::mutex mutex_;
  std::condition_variable ready_;
  struct SnapshotFrame {std::uint64_t frame;std::int64_t time;VisionGroundFrame ground;};
  std::deque<SnapshotFrame> history_;
  std::optional<Raw> pending_;
  bool stopped_ = false;
  std::thread worker_;
};

// Fixed profile only. Uses the macOS image codec, not the CARLA renderer.
std::string EncodeVisionJpeg(std::string_view bgra);

} // namespace carla_ego_runtime
