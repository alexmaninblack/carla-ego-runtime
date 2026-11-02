// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#pragma once
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace carla_ego_runtime {
// Metadata and actual physical-frame facts only, never images or actuator I/O.
// Ownership is the selected Source/media epoch. Every cache is bounded.
class VisionExchange {
public:
  explicit VisionExchange(std::string source_id);
  void Open(std::string epoch);
  void Close();
  void Snapshot(std::uint64_t frame,std::int64_t time_ns,double speed_mps);
  void Capture(std::string metadata,std::chrono::steady_clock::time_point acquired,std::string calibration={});
  std::optional<std::string> Context(std::string_view source,std::string_view epoch,std::uint64_t frame) const;
  std::string Publish(std::string_view assessment);
  std::optional<std::string> Latest() const;
  // Exact native-only v2 display envelope; no browser projection change.
  std::optional<std::string> Display() const;
  // Bounded identity-free projection through the existing Source status owner.
  std::string Observation() const;
private:
  struct Fact {std::uint64_t frame;std::int64_t time;double speed;};
  struct Record {std::string context;std::chrono::steady_clock::time_point acquired;};
  mutable std::mutex mutex_;
  const std::string source_;
  std::string epoch_;
  std::deque<Fact> facts_;
  std::deque<Record> records_;
  std::string latest_,visualization_,mark_,producer_epoch_,binding_,hash_;
  std::uint64_t sequence_=0,frame_=0;
  std::int64_t simulation_time_=-1;
  std::chrono::steady_clock::time_point received_,rate_start_;
  unsigned rate_count_=0;
};
} // namespace carla_ego_runtime
