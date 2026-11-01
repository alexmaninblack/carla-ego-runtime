// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_camera.hpp"
#include "carla_ego_runtime/viss_access.hpp"

#include <boost/json.hpp>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <array>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace carla_ego_runtime {
namespace {
std::string Hex(const unsigned char *bytes, std::size_t count) {
  constexpr auto hex = "0123456789abcdef";
  std::string out;out.reserve(count*2);
  for(std::size_t i=0;i<count;++i){out+=hex[bytes[i]>>4];out+=hex[bytes[i]&15];}
  return out;
}
std::string Digest(std::string_view value) {
  std::array<unsigned char,SHA256_DIGEST_LENGTH> digest{};
  SHA256(reinterpret_cast<const unsigned char *>(value.data()),value.size(),digest.data());
  return Hex(digest.data(),digest.size());
}
std::string Epoch() {
  std::array<unsigned char,16> bytes{};
  if(RAND_bytes(bytes.data(),bytes.size())!=1)throw std::runtime_error("CAMERA_EPOCH_UNAVAILABLE");
  bytes[6]=(bytes[6]&15)|64;bytes[8]=(bytes[8]&63)|128;
  const auto h=Hex(bytes.data(),bytes.size());
  return h.substr(0,8)+"-"+h.substr(8,4)+"-"+h.substr(12,4)+"-"+h.substr(16,4)+"-"+h.substr(20);
}
}

VisionCameraFrames::VisionCameraFrames(std::string source_id,bool services)
    : source_id_(std::move(source_id)),calibration_id_(services?VisionCalibrationId():Digest(
      "front-rgb-jpeg-720p-v1|1280x720|hfov=50|x=1.6|y=0|z=1.5|pitch=0|yaw=0|roll=0|rigid|jpeg=85")),exchange_(std::make_shared<VisionExchange>(source_id_)),services_(services) {
  if(!IsCanonicalUuid(source_id_))throw std::invalid_argument("CAMERA_SOURCE_INVALID");
}

std::string VisionCameraFrames::Open(std::uint64_t generation,std::uint64_t minimum_frame) {
  if(generation==0 || generation>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    throw std::invalid_argument("CAMERA_GENERATION_INVALID");
  std::lock_guard lock(mutex_);
  epoch_=Epoch();last_frame_=minimum_frame;last_time_=-1;latest_.reset();
  exchange_->Open(epoch_);
  boost::json::object binding{{"sourceId",source_id_},{"sourceEpoch",epoch_},{"cameraId","front"},
    {"calibrationId",calibration_id_},{"assignmentGeneration",generation}};
  return boost::json::serialize(binding);
}
void VisionCameraFrames::Close(){std::lock_guard lock(mutex_);epoch_.clear();latest_.reset();exchange_->Close();}
bool VisionCameraFrames::active() const{std::lock_guard lock(mutex_);return !epoch_.empty();}
std::string VisionCameraFrames::epoch() const{std::lock_guard lock(mutex_);return epoch_;}
std::string VisionCameraFrames::calibration_id() const{return calibration_id_;}

bool VisionCameraFrames::Publish(std::uint64_t frame,std::int64_t world_ns,std::int64_t sensor_ns,
    std::string jpeg,std::string_view epoch,std::chrono::steady_clock::time_point acquired,std::string calibration) {
  if(frame>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) || world_ns<0 || sensor_ns<0
      || (world_ns>sensor_ns?world_ns-sensor_ns:sensor_ns-world_ns)>75000000
      || jpeg.empty() || jpeg.size()>4194304)return false;
  const auto hash=Digest(jpeg);
  std::lock_guard lock(mutex_);
  if(epoch_.empty() || epoch_!=epoch || frame<=last_frame_ || world_ns<=last_time_
      || acquired>std::chrono::steady_clock::now()
      || std::chrono::steady_clock::now()-acquired>std::chrono::seconds(1))return false;
  if (latest_ && latest_.use_count()==1) latest_.reset();
  std::erase_if(retained_,[](const auto &item){return item.expired();});
  if (retained_.size()>=2) return false;
  boost::json::object info{{"schemaVersion",1},{"profile","front-rgb-jpeg-720p-v1"},
    {"sourceId",source_id_},{"sourceEpoch",epoch_},{"cameraId","front"},{"calibrationId",calibration_id_},
    {"frame",frame},{"simulationTimeNs",world_ns},{"sensorSimulationTimeNs",sensor_ns},
    {"clock","CARLA_WORLD_SNAPSHOT_FRAME_MATCH"},{"encoding","JPEG"},{"width",1280},{"height",720},
    {"payloadBytes",jpeg.size()},{"sha256",hash}};
  auto value=std::make_shared<VisionJpegFrame>();value->frame=frame;value->metadata=boost::json::serialize(info);
  value->jpeg=std::move(jpeg);value->received=acquired;
  exchange_->Capture(value->metadata,acquired,std::move(calibration));
  latest_=std::move(value);retained_.push_back(latest_);last_frame_=frame;last_time_=world_ns;return true;
}

std::shared_ptr<const VisionJpegFrame> VisionCameraFrames::Latest(std::uint64_t after) const {
  std::lock_guard lock(mutex_);
  if(!latest_ || latest_->frame<=after || std::chrono::steady_clock::now()-latest_->received>std::chrono::seconds(1))return {};
  return latest_;
}
} // namespace carla_ego_runtime
