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
// CARLA sensor measurements carry Unreal's left-handed FRotator convention.
// Use it explicitly: the installed SDK's sign-corrected convenience methods
// are not the server's rigid attachment transform for nonzero pitch/roll.
// Offset is in the parent's forward/right/up coordinates; no actor is queried.
VisionMatrix4 VisionCarlaWorldToLocal(const VisionVector& location,
                                    const VisionVector& rotation_degrees,
                                    const VisionVector& rigid_offset={0.,0.,0.});
// Complete immutable intrinsics/mount/model/projection profile, distinct from
// the evaluated mapping of each physical image's actual pose/road plane.
std::string VisionCalibrationProfile();
std::string VisionCalibrationId();
std::string VisionFrameCalibration(const VisionGroundFrame&,const VisionMatrix4& actual_world_to_camera);
} // namespace carla_ego_runtime
