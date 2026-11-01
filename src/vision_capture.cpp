// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_capture.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace carla_ego_runtime {
namespace {
std::optional<std::int64_t> Nanoseconds(double seconds) {
  // Leave rounding headroom and reject non-finite/negative/out-of-range input.
  if (!std::isfinite(seconds) || seconds < 0 || seconds >= 9.22e9) return {};
  return static_cast<std::int64_t>(std::llround(seconds * 1e9));
}
}

VisionCapture::VisionCapture(std::shared_ptr<VisionCameraFrames> frames, Encoder encoder)
    : frames_(std::move(frames)), encoder_(std::move(encoder)) {
  if (!frames_ || !encoder_) throw std::invalid_argument("CAMERA_ENCODER_INVALID");
  worker_ = std::thread([this] { Work(); });
}
VisionCapture::~VisionCapture() { Stop(); }
void VisionCapture::Stop() {
  { std::lock_guard lock(mutex_); stopped_ = true; pending_.reset(); }
  ready_.notify_all();
  if (worker_.joinable()) worker_.join();
}
void VisionCapture::Snapshot(std::uint64_t frame, double seconds,VisionGroundFrame ground) {
  const auto ns = Nanoseconds(seconds);
  if (!ns) { frames_->Close(); return; }
  {
    std::lock_guard lock(mutex_);
    if (stopped_) return;
    if (!history_.empty() && (frame <= history_.back().frame || *ns <= history_.back().time)) {
      // A world reset terminates the old stream. Reconnect must get a new epoch.
      frames_->Close(); pending_.reset(); history_.clear();
    }
    history_.push_back({frame, *ns,std::move(ground)});
    if (history_.size() > 128) history_.pop_front();
  }
  ready_.notify_one();
}
void VisionCapture::Image(std::uint64_t frame, double seconds, std::string bgra,VisionMatrix4 camera) {
  const auto acquired = std::chrono::steady_clock::now();
  const auto ns = Nanoseconds(seconds);
  if (!ns || bgra.size() != 1280 * 720 * 4) return;
  const auto epoch = frames_->epoch();
  if (epoch.empty()) return;
  {
    std::lock_guard lock(mutex_);
    if (stopped_) return;
    // Replacement, not a FIFO; an old in-flight encoder retains its old token.
    pending_ = Raw{frame, *ns, epoch, std::move(bgra), acquired,camera};
  }
  ready_.notify_one();
}
void VisionCapture::Work() {
  std::unique_lock lock(mutex_);
  while (!stopped_) {
    ready_.wait(lock, [this] { return stopped_ || pending_.has_value(); });
    if (stopped_) break;
    const auto matched = std::find_if(history_.begin(), history_.end(),
        [this](const auto &item) { return item.frame == pending_->frame; });
    if (matched == history_.end()) {
      if ((!history_.empty() && pending_->frame < history_.front().frame) ||
          std::chrono::steady_clock::now() - pending_->acquired >= std::chrono::seconds(1)) {
        pending_.reset(); continue;
      }
      ready_.wait_until(lock, pending_->acquired + std::chrono::seconds(1));
      continue;
    }
    auto raw = std::move(*pending_); pending_.reset();
    const auto world_ns = matched->time;const auto ground=matched->ground;
    lock.unlock();
    try {
      if (raw.epoch == frames_->epoch() &&
          std::abs(world_ns - raw.sensor_ns) <= 75000000 &&
          std::chrono::steady_clock::now() - raw.acquired < std::chrono::seconds(1)) {
        auto jpeg = encoder_(raw.bgra);
        const auto calibration=frames_->services()?VisionFrameCalibration(ground,raw.camera):std::string{};
        frames_->Publish(raw.frame, world_ns, raw.sensor_ns, std::move(jpeg), raw.epoch, raw.acquired,calibration);
      }
    } catch (const std::exception &) {
      // An encoder failure cannot refresh pixels or stop the tick owner.
    }
    lock.lock();
  }
}
} // namespace carla_ego_runtime
