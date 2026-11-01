// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_camera.hpp"
#include <boost/json.hpp>
#include <chrono>
#include <iostream>
#include <stdexcept>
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
  std::this_thread::sleep_for(std::chrono::milliseconds(1010));Check(!exchange->Latest()&&!exchange->Context(source,epoch,1),"expiry clears display/context");
  observation=j::parse(exchange->Observation()).as_object();Check(observation.at("reason")=="RESULT_STALE"&&observation.at("path").is_null()&&observation.at("lead").is_null(),"stale public results withheld");
  Check(exchange->Publish(j::serialize(value))=="IDEMPOTENT"&&!exchange->Latest(),"duplicate cannot revive stale display");
  camera.Close();Check(!exchange->Latest()&&!exchange->Context(source,epoch,1),"detach clears");Reject([&]{exchange->Publish(j::serialize(value));});
  observation=j::parse(exchange->Observation()).as_object();Check(observation.at("reason")=="SOURCE_NOT_SELECTED"&&observation.at("reference").is_null(),"detach clears public reference");
  std::cout<<"Vision exact physical context, schema/replay/absence/expiry/detach units: PASS\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
