// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_camera.hpp"
#include <boost/json.hpp>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
using namespace carla_ego_runtime;
namespace j=boost::json;
void Check(bool ok,const char* code){if(!ok)throw std::runtime_error(code);}
template<class F>void Reject(F&& fn){bool denied=false;try{fn();}catch(const std::exception&){denied=true;}Check(denied,"invalid result accepted");}
j::object Frame(const j::object& meta){return {{"frame",meta.at("frame")},{"simulationTimeNs",meta.at("simulationTimeNs")},
  {"sensorSimulationTimeNs",meta.at("sensorSimulationTimeNs")},{"sha256",meta.at("sha256")}};}
int main(){try{
  const std::string source="11111111-2222-4333-8444-555555555555";
  VisionCameraFrames camera(source);camera.Open(1,0);auto exchange=camera.exchange();const auto epoch=camera.epoch();
  exchange->Snapshot(1,100000000,4.);exchange->Snapshot(2,200000000,5.);
  Check(camera.Publish(1,100000000,100000000,"one",epoch),"publish1");auto a=j::parse(camera.Latest(0)->metadata).as_object();
  Check(camera.Publish(2,200000000,200000000,"two",epoch),"publish2");auto b=j::parse(camera.Latest(1)->metadata).as_object();
  const auto context=exchange->Context(source,epoch,1);Check(bool(context),"exact context history survives newer image");
  auto c=j::parse(*context).as_object();Check(c.at("dynamics").as_object().at("speedMps")==4.,"speed belongs to original frame");
  Check(!c.at("vehicleProfile").as_object().at("available").as_bool(),"no borrowed geometry");
  Check(!exchange->Context(source,epoch,3),"missing frame unavailable");Check(!exchange->Context(source,source,1),"wrong epoch unavailable");
  j::object producer{{"epoch","00000000-0000-4000-8000-000000000001"},{"sequence",1},{"serviceVersion","0.1.0"}};
  j::object input=producer;input["modelProfile"]="vision-pilot-fp32-v1";input["preprocessingProfile"]="carla-forward-720p-fov50-v1";
  auto binding=c.at("binding").as_object();binding["componentEpoch"]="00000000-0000-4000-8000-000000000002";
  j::object value{{"schemaVersion",1},{"kind","assessment"},{"binding",binding},{"frames",j::array{Frame(a),Frame(b)}},{"producer",producer},{"input",input},
    {"state","WARMING"},{"reason","FIRST_INPUT"},{"deltaSimulationNs",nullptr},
    {"lead",j::object{{"valid",false},{"present",nullptr},{"distanceMetres",nullptr},{"relativeSpeedMps",nullptr},{"distanceStddevMetres",nullptr}}},
    {"path",j::object{{"valid",false},{"points",nullptr},{"crossTrackMetres",nullptr},{"yawRadians",nullptr},{"curvaturePerMetre",nullptr}}},
    {"plan",j::object{{"valid",false},{"accelerationMps2",nullptr},{"steeringRadians",nullptr}}},{"timingsMs",j::object{{"total",1.}}}};
  value["reason"]=source; // An arbitrary UUID-shaped label stays server-side.
  Check(exchange->Publish(j::serialize(value))=="CURRENT","valid warming accepted");Check(bool(exchange->Latest()),"real latest");
  const auto public_wire=exchange->Observation();auto observation=j::parse(public_wire).as_object();
  Check(public_wire.size()<=3072&&public_wire.find(source)==std::string::npos&&public_wire.find(epoch)==std::string::npos
    &&public_wire.find(std::string(binding.at("componentEpoch").as_string()))==std::string::npos,"Source observation has no full associations");
  Check(observation.at("reason")=="ANALYSIS_STATUS"&&observation.at("shadowOnly").as_bool()&&observation.at("frame")==2,"opaque bounded observation");
  Check(exchange->Publish(j::serialize(value))=="IDEMPOTENT","exact duplicate");
  auto reordered=value;reordered.erase("kind");reordered["kind"]="assessment";Check(exchange->Publish(j::serialize(reordered))=="IDEMPOTENT","member order not identity");
  auto bad=value;bad["reason"]="CHANGED";Reject([&]{exchange->Publish(j::serialize(bad));});
  bad=value;bad["producer"].as_object()["sequence"]=2;Reject([&]{exchange->Publish(j::serialize(bad));});
  auto duplicate=j::serialize(value);duplicate.insert(1,"\"kind\":\"assessment\",");Reject([&]{exchange->Publish(duplicate);});
  duplicate=j::serialize(value);duplicate.insert(1,"\"k\\u0069nd\":\"assessment\",");Reject([&]{exchange->Publish(duplicate);});
  bad=value;bad["extra"]=true;Reject([&]{exchange->Publish(j::serialize(bad));});
  bad=value;bad["lead"].as_object()["valid"]=true;Reject([&]{exchange->Publish(j::serialize(bad));});
  const auto publish_frame=[&](unsigned number,std::string_view live_epoch) {
    const auto stamp=number*100000000LL;
    Check(camera.Publish(number,stamp,stamp,"jpeg-"+std::to_string(number),live_epoch),"ordered capture admitted");
    const auto latest=camera.Latest(number-1);
    Check(latest && latest->frame==number,"ordered capture retained");
    return Frame(j::parse(latest->metadata).as_object());
  };
  auto second=value;
  second["producer"].as_object()["sequence"]=2;
  second["input"].as_object()["sequence"]=2;
  second["frames"]=j::array{publish_frame(3,epoch),publish_frame(4,epoch)};
  Check(exchange->Publish(j::serialize(second))=="CURRENT","next frame pair and sequence accepted");
  auto replay=second;
  replay["producer"].as_object()["sequence"]=1;
  replay["frames"]=j::array{publish_frame(5,epoch),publish_frame(6,epoch)};
  Reject([&]{exchange->Publish(j::serialize(replay));}); // Even with newer frames.
  auto older_frames=value;
  older_frames["producer"].as_object()["sequence"]=3;
  Reject([&]{exchange->Publish(j::serialize(older_frames));}); // Even with a newer sequence.
  Check(j::parse(exchange->Observation()).as_object().at("sequence")==2,"replays do not advance the high-water mark");
  Check(exchange->Publish(j::serialize(second))=="IDEMPOTENT","latest exact duplicate does not republish");
  std::this_thread::sleep_for(std::chrono::milliseconds(1010));Check(!exchange->Latest()&&!exchange->Context(source,epoch,1),"expiry clears display/context");
  observation=j::parse(exchange->Observation()).as_object();Check(observation.at("reason")=="RESULT_STALE"&&observation.at("path").is_null()&&observation.at("lead").is_null(),"stale public results withheld");
  Check(exchange->Publish(j::serialize(second))=="IDEMPOTENT"&&!exchange->Latest(),"duplicate cannot revive stale display");
  camera.Close();Check(!exchange->Latest()&&!exchange->Context(source,epoch,1),"detach clears");Reject([&]{exchange->Publish(j::serialize(second));});
  observation=j::parse(exchange->Observation()).as_object();Check(observation.at("reason")=="SOURCE_NOT_SELECTED"&&observation.at("reference").is_null(),"detach clears public reference");
  camera.Open(2,0);const auto new_epoch=camera.epoch();
  Check(new_epoch!=epoch&&!exchange->Latest()&&!exchange->Context(source,epoch,4),"reattach starts with a new empty epoch");
  auto first_in_new_epoch=value;
  first_in_new_epoch["binding"].as_object()["sourceEpoch"]=new_epoch;
  first_in_new_epoch["frames"]=j::array{publish_frame(1,new_epoch),publish_frame(2,new_epoch)};
  Reject([&]{exchange->Publish(j::serialize(second));});
  Check(exchange->Publish(j::serialize(first_in_new_epoch))=="CURRENT","new epoch can start at sequence one");
  Check(j::parse(exchange->Observation()).as_object().at("sequence")==1,"old epoch cannot advance new high-water mark");
  camera.Close();
  VisionCameraFrames native(source,true);native.Open(1,0);const auto native_epoch=native.epoch();
  const auto calibration=j::serialize(j::object{{"available",true},{"profile",j::object{{"id",native.calibration_id()}}}});
  Check(native.Publish(1,100000000,100000000,"one",native_epoch,std::chrono::steady_clock::now(),calibration),"native display first");
  auto na=j::parse(native.Latest(0)->metadata).as_object();
  Check(native.Publish(2,200000000,200000000,"two",native_epoch,std::chrono::steady_clock::now(),calibration),"native display second");
  auto nb=j::parse(native.Latest(1)->metadata).as_object();
  Check(native.Publish(3,300000000,300000000,"newer",native_epoch,std::chrono::steady_clock::now(),calibration),"newer camera precedes old result");
  auto nv=value;auto nbind=nv.at("binding").as_object();nbind["sourceEpoch"]=native_epoch;nbind["calibrationId"]=native.calibration_id();nv["binding"]=nbind;
  nv["frames"]=j::array{Frame(na),Frame(nb)};nv["state"]="AVAILABLE";nv["reason"]="CURRENT";
  const j::object visual{{"pathValid",true},{"path",j::array{j::array{100.,200.},j::array{300.,400.}}},
    {"detectionsValid",true},{"detections",j::array{j::object{{"box",j::array{10.,20.,30.,40.}},{"score",.8},{"classId",1}}}}};
  j::object envelope{{"schemaVersion",2},{"kind","assessment-display"},{"assessment",nv},{"visualization",visual}};
  Check(native.exchange()->Publish(j::serialize(envelope))=="CURRENT","strict native display envelope accepted");
  auto display=j::parse(native.NativeDisplay()).as_object();
  Check(display.at("state")=="AVAILABLE"&&display.at("frame").as_object().at("frame")==2
    &&display.at("image").as_object().at("base64")=="dHdv","exact processed image, never newer frame");
  Check(display.at("visualization")==visual,"actual bounded annotations preserved");
  const auto browser=native.exchange()->Observation();
  Check(browser.find("detections")==std::string::npos&&browser.find("base64")==std::string::npos
    &&browser.find(source)==std::string::npos&&browser.find(native_epoch)==std::string::npos,"native display never widens browser DTO");
  auto changed=envelope;changed.at("visualization").as_object()["path"]=j::array{j::array{50.,100.}};
  Reject([&]{native.exchange()->Publish(j::serialize(changed));});
  auto invalid=envelope;invalid.at("assessment").as_object()["state"]="UNAVAILABLE";
  Reject([&]{native.exchange()->Publish(j::serialize(invalid));});
  for(unsigned i=4;i<=23;++i)Check(native.Publish(i,i*100000000LL,i*100000000LL,std::string(524288,'x'),native_epoch),"bounded display replacements");
  Check(native.DisplayRetainedBytes()<=8388608,"independent display cache byte bound");
  display=j::parse(native.NativeDisplay()).as_object();
  Check(display.at("state")=="IMAGE_ONLY"&&display.at("visualization").is_null()&&display.at("frame").as_object().at("frame")==23,
    "evicted analyzed frame clears overlays, never reuses them on new pixels");
  Check(!native.Publish(1,100000000,100000000,"regression",native_epoch)&&native.DisplayRetainedBytes()==0
    &&j::parse(native.NativeDisplay()).as_object().at("image").is_null(),"regression clears native presentation cache");
  native.Close();Check(native.DisplayRetainedBytes()==0&&j::parse(native.NativeDisplay()).as_object().at("image").is_null(),"close clears native pixels");
  std::cout<<"Vision exact context, publication order, native matched display, schema/replay/expiry/detach units: PASS\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
