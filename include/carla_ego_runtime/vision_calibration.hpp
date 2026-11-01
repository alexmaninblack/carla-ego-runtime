// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <string>

namespace carla_ego_runtime {
using VisionVector=std::array<double,3>;
using VisionMatrix4=std::array<double,16>;
struct VisionGroundFrame {
  bool available=false;
  VisionVector origin{},forward{},left{},normal{};
  VisionMatrix4 expected_world_to_camera{};
};
// Complete immutable intrinsics/mount/model/projection profile, distinct from
// the evaluated mapping of each physical image's actual pose/road plane.
std::string VisionCalibrationProfile();
std::string VisionCalibrationId();
std::string VisionFrameCalibration(const VisionGroundFrame&,const VisionMatrix4& actual_world_to_camera);
} // namespace carla_ego_runtime
