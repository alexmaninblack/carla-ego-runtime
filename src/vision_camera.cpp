// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_camera.hpp"
#include "carla_ego_runtime/viss_access.hpp"

#include <boost/json.hpp>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/evp.h>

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
  epoch_=Epoch();last_frame_=minimum_frame;last_time_=-1;latest_.reset();display_.clear();display_bytes_=0;
  exchange_->Open(epoch_);
  boost::json::object binding{{"sourceId",source_id_},{"sourceEpoch",epoch_},{"cameraId","front"},
    {"calibrationId",calibration_id_},{"assignmentGeneration",generation}};
  return boost::json::serialize(binding);
}
void VisionCameraFrames::Close(){std::lock_guard lock(mutex_);epoch_.clear();latest_.reset();display_.clear();display_bytes_=0;exchange_->Close();}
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
  if(services_&&!epoch_.empty()&&epoch_==epoch&&(frame<last_frame_||world_ns<last_time_)){
    display_.clear();display_bytes_=0;return false;}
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
  if(services_){
    while(!display_.empty()&&(display_.size()>=16||display_bytes_+value->jpeg.size()>8388608
        ||std::chrono::steady_clock::now()-display_.front().received>std::chrono::seconds(1))){
      display_bytes_-=display_.front().jpeg.size();display_.pop_front();}
    display_.push_back(*value);display_bytes_+=value->jpeg.size();
  }
  latest_=std::move(value);retained_.push_back(latest_);last_frame_=frame;last_time_=world_ns;return true;
}

std::shared_ptr<const VisionJpegFrame> VisionCameraFrames::Latest(std::uint64_t after) const {
  std::lock_guard lock(mutex_);
  if(!latest_ || latest_->frame<=after || std::chrono::steady_clock::now()-latest_->received>std::chrono::seconds(1))return {};
  return latest_;
}
void VisionCameraFrames::PruneDisplay(std::chrono::steady_clock::time_point now) const{
  while(!display_.empty()&&now-display_.front().received>std::chrono::seconds(1)){
    display_bytes_-=display_.front().jpeg.size();display_.pop_front();}
}
std::size_t VisionCameraFrames::DisplayRetainedBytes() const{std::lock_guard lock(mutex_);PruneDisplay(std::chrono::steady_clock::now());return display_bytes_;}

std::string VisionCameraFrames::NativeDisplay() const{
  namespace j=boost::json;std::lock_guard lock(mutex_);const auto now=std::chrono::steady_clock::now();
  PruneDisplay(now);
  j::object out{{"schemaVersion",1},{"kind","native-vision-display"},{"sourceId",source_id_},{"state","UNAVAILABLE"},
    {"reason","SOURCE_NOT_SELECTED"},{"captureAgeMs",nullptr},{"frame",nullptr},{"image",nullptr},{"visualization",nullptr},{"serviceVersions",nullptr}};
  if(!services_||epoch_.empty())return j::serialize(out);
  out["reason"]="INPUT_UNAVAILABLE";const VisionJpegFrame* selected=nullptr;std::optional<std::string> result=exchange_->Display();
  if(result){
    const auto envelope=j::parse(*result).as_object();const auto& a=envelope.at("assessment").as_object();
    const auto& binding=a.at("binding").as_object();const auto& wanted=a.at("frames").as_array()[1].as_object();
    for(const auto& image:display_){
      const auto m=j::parse(image.metadata).as_object();
      if(m.at("sourceId")==binding.at("sourceId")&&m.at("sourceEpoch")==binding.at("sourceEpoch")
          &&m.at("calibrationId")==binding.at("calibrationId")&&m.at("cameraId")==binding.at("cameraId")
          &&m.at("frame")==wanted.at("frame")&&m.at("sha256")==wanted.at("sha256")
          &&m.at("simulationTimeNs")==wanted.at("simulationTimeNs")&&m.at("sensorSimulationTimeNs")==wanted.at("sensorSimulationTimeNs")
          &&now-image.received<=std::chrono::seconds(1)){selected=&image;break;}
    }
    if(selected&&a.at("state")=="AVAILABLE"){
      out["state"]="AVAILABLE";out["reason"]="CURRENT";out["visualization"]=envelope.at("visualization");
      out["serviceVersions"]=j::object{{"perception",a.at("input").as_object().at("serviceVersion")},{"assessment",a.at("producer").as_object().at("serviceVersion")}};
    }
  }
  if(!selected&&!display_.empty()&&now-display_.back().received<=std::chrono::seconds(1))selected=&display_.back();
  if(!selected)return j::serialize(out);
  if(selected->jpeg.size()>1048576){out["state"]="UNAVAILABLE";out["reason"]="DISPLAY_TOO_LARGE";out["visualization"]=nullptr;out["serviceVersions"]=nullptr;return j::serialize(out);}
  if(out.at("state")!="AVAILABLE"){out["state"]="IMAGE_ONLY";out["reason"]=result?"FRAME_NOT_RETAINED":"WAITING_FOR_ANALYSIS";out["visualization"]=nullptr;out["serviceVersions"]=nullptr;}
  const auto meta=j::parse(selected->metadata).as_object();
  out["frame"]=j::object{{"frame",meta.at("frame")},{"simulationTimeNs",meta.at("simulationTimeNs")},{"sensorSimulationTimeNs",meta.at("sensorSimulationTimeNs")},{"sha256",meta.at("sha256")}};
  std::string encoded(4*((selected->jpeg.size()+2)/3)+1,'\0');const int count=EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()),reinterpret_cast<const unsigned char*>(selected->jpeg.data()),static_cast<int>(selected->jpeg.size()));encoded.resize(count);
  out["image"]=j::object{{"encoding","JPEG"},{"width",1280},{"height",720},{"bytes",selected->jpeg.size()},{"sha256",meta.at("sha256")},{"base64",std::move(encoded)}};
  out["captureAgeMs"]=std::chrono::duration<double,std::milli>(now-selected->received).count();return j::serialize(out);
}
} // namespace carla_ego_runtime
