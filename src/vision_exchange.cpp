// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_exchange.hpp"
#include "carla_ego_runtime/viss_access.hpp"
#include <boost/json.hpp>
#include <openssl/sha.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <vector>

namespace carla_ego_runtime {
namespace {
namespace j=boost::json;
using Clock=std::chrono::steady_clock;
void Require(bool ok){if(!ok)throw std::invalid_argument("VISION_RESULT_REJECTED");}
const j::object& Fields(const j::value& value,std::initializer_list<std::string_view> names){
  Require(value.is_object());const auto& o=value.as_object();Require(o.size()==names.size());for(auto n:names)Require(o.contains(n));return o;
}
std::string String(const j::value& value){Require(value.is_string());return std::string(value.as_string());}
std::uint64_t Integer(const j::value& value,std::uint64_t minimum=0){
  Require(value.is_uint64() || (value.is_int64() && value.as_int64()>=0));
  const auto n=value.is_uint64()?value.as_uint64():static_cast<std::uint64_t>(value.as_int64());
  Require(n>=minimum && n<=static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()));return n;
}
double Number(const j::value& value,double minimum=-std::numeric_limits<double>::infinity(),double maximum=std::numeric_limits<double>::infinity()){
  Require(value.is_number());const auto n=value.is_double()?value.as_double():value.is_int64()?static_cast<double>(value.as_int64()):static_cast<double>(value.as_uint64());
  Require(std::isfinite(n)&&n>=minimum&&n<=maximum);return n;
}
bool Boolean(const j::value& value){Require(value.is_bool());return value.as_bool();}
void Nulls(const j::object& o,std::initializer_list<std::string_view> names){for(auto n:names)Require(o.at(n).is_null());}
void Label(const j::value& value){const auto s=String(value);Require(!s.empty()&&s.size()<=128);
  Require((s[0]>='a'&&s[0]<='z')||(s[0]>='A'&&s[0]<='Z')||(s[0]>='0'&&s[0]<='9'));
  for(char c:s)Require((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.'||c==':');}
void Uuid(const j::value& value){Require(IsCanonicalUuid(String(value)));}
void Version(const j::value& value){const auto s=String(value);std::size_t start=0;unsigned count=0;
  for(std::size_t i=0;i<=s.size();++i)if(i==s.size()||s[i]=='.'){
    Require(i>start&&i-start<=9&&(i-start==1||s[start]!='0'));for(auto k=start;k<i;++k)Require(s[k]>='0'&&s[k]<='9');start=i+1;++count;}
  Require(count==3);}

// Closed ASCII member names: reject duplicate and escaped key aliases before
// Boost.JSON's object replacement semantics can erase that evidence.
bool UnsafeKeys(std::string_view input){
  struct Frame{bool object,key;std::set<std::string> keys;};std::vector<Frame> stack;
  for(std::size_t i=0;i<input.size();){const char c=input[i++];
    if(c=='{'||c=='['){if(stack.size()>=16)return true;stack.push_back({c=='{',c=='{',{}});continue;}
    if(c=='}'||c==']'){if(!stack.empty())stack.pop_back();continue;}
    if(c==','){if(!stack.empty()&&stack.back().object)stack.back().key=true;continue;}
    if(c!='"')continue;std::string key;bool escaped=false;
    while(i<input.size()){char q=input[i++];if(q=='\\'){escaped=true;if(i<input.size())++i;}else if(q=='"')break;else key+=q;}
    if(!stack.empty()&&stack.back().object&&stack.back().key){if(escaped||!stack.back().keys.insert(key).second)return true;stack.back().key=false;}
  }return false;
}
j::value Parse(std::string_view raw){Require(!raw.empty()&&raw.size()<=65536&&!UnsafeKeys(raw));return j::parse(raw);}
j::value Canonical(j::value value){
  if(value.is_object()){j::object sorted;std::set<std::string> keys;for(const auto& row:value.as_object())keys.insert(std::string(row.key()));
    for(const auto& key:keys)sorted[key]=Canonical(value.as_object().at(key));return sorted;}
  if(value.is_array())for(auto& row:value.as_array())row=Canonical(std::move(row));return value;
}
std::string Digest(const j::value& value){const auto raw=j::serialize(Canonical(value));std::array<unsigned char,SHA256_DIGEST_LENGTH> bytes{};
  SHA256(reinterpret_cast<const unsigned char*>(raw.data()),raw.size(),bytes.data());std::string hash;constexpr auto hex="0123456789abcdef";
  for(auto b:bytes){hash+=hex[b>>4];hash+=hex[b&15];}return hash;}
void Frame(const j::value& value){const auto& f=Fields(value,{"frame","simulationTimeNs","sensorSimulationTimeNs","sha256"});
  Integer(f.at("frame"));const auto w=Integer(f.at("simulationTimeNs")),s=Integer(f.at("sensorSimulationTimeNs"));Require((w>s?w-s:s-w)<=75000000);Require(IsCanonicalSha256(String(f.at("sha256"))));}
void Binding(const j::value& value){const auto& b=Fields(value,{"componentEpoch","sourceId","sourceEpoch","cameraId","calibrationId"});
  for(auto key:{"componentEpoch","sourceId","sourceEpoch"})Uuid(b.at(key));Require(String(b.at("cameraId"))=="front");Label(b.at("calibrationId"));}
void Producer(const j::value& value){const auto& o=Fields(value,{"epoch","sequence","serviceVersion"});Uuid(o.at("epoch"));Integer(o.at("sequence"),1);Version(o.at("serviceVersion"));}
void Assessment(const j::value& value){
  const auto& o=Fields(value,{"schemaVersion","kind","binding","frames","producer","input","state","reason","deltaSimulationNs","lead","path","plan","timingsMs"});
  Require(Integer(o.at("schemaVersion"))==1&&String(o.at("kind"))=="assessment");Binding(o.at("binding"));Producer(o.at("producer"));
  const auto& fs=o.at("frames");Require(fs.is_array()&&fs.as_array().size()==2);for(const auto& f:fs.as_array())Frame(f);
  const auto& first=fs.as_array()[0].as_object();const auto& last=fs.as_array()[1].as_object();
  Require(Integer(first.at("frame"))<Integer(last.at("frame"))&&Integer(first.at("simulationTimeNs"))<Integer(last.at("simulationTimeNs"))
    &&Integer(first.at("sensorSimulationTimeNs"))<Integer(last.at("sensorSimulationTimeNs")));
  const auto dt=Integer(last.at("simulationTimeNs"))-Integer(first.at("simulationTimeNs"));Require(dt>=80000000&&dt<=120000000);
  const auto& in=Fields(o.at("input"),{"epoch","sequence","serviceVersion","modelProfile","preprocessingProfile"});
  Uuid(in.at("epoch"));Integer(in.at("sequence"),1);Version(in.at("serviceVersion"));
  Require(String(in.at("modelProfile"))=="vision-pilot-fp32-v1"&&String(in.at("preprocessingProfile"))=="carla-forward-720p-fov50-v1");
  const auto state=String(o.at("state"));Require(state=="WARMING"||state=="AVAILABLE"||state=="UNAVAILABLE"||state=="INCOMPATIBLE");Label(o.at("reason"));
  if(!o.at("deltaSimulationNs").is_null())Require(Integer(o.at("deltaSimulationNs"),1)<=1000000000);
  const auto& lead=Fields(o.at("lead"),{"valid","present","distanceMetres","relativeSpeedMps","distanceStddevMetres"});const bool lv=Boolean(lead.at("valid"));
  if(!lv)Nulls(lead,{"present","distanceMetres","relativeSpeedMps","distanceStddevMetres"});
  else if(Boolean(lead.at("present"))){Number(lead.at("distanceMetres"),0,150);Number(lead.at("relativeSpeedMps"),-120,120);Number(lead.at("distanceStddevMetres"),0,150);}
  else Nulls(lead,{"distanceMetres","relativeSpeedMps","distanceStddevMetres"});
  const auto& path=Fields(o.at("path"),{"valid","points","crossTrackMetres","yawRadians","curvaturePerMetre"});const bool pv=Boolean(path.at("valid"));
  if(!pv)Nulls(path,{"points","crossTrackMetres","yawRadians","curvaturePerMetre"});
  else {const auto& points=path.at("points");Require(points.is_array()&&!points.as_array().empty()&&points.as_array().size()<=64);
    for(const auto& pt:points.as_array()){Require(pt.is_array()&&pt.as_array().size()==2);for(const auto& n:pt.as_array())Number(n);}
    Number(path.at("crossTrackMetres"));Number(path.at("yawRadians"),-3.141592653589793,3.141592653589793);Number(path.at("curvaturePerMetre"));}
  const auto& plan=Fields(o.at("plan"),{"valid","accelerationMps2","steeringRadians"});const bool valid=Boolean(plan.at("valid"));
  if(!valid)Nulls(plan,{"accelerationMps2","steeringRadians"});
  else {Require(state=="AVAILABLE"&&lv&&pv);Number(plan.at("accelerationMps2"));const auto& angles=plan.at("steeringRadians");
    Require(angles.is_array()&&!angles.as_array().empty()&&angles.as_array().size()<=64);for(const auto& a:angles.as_array())Number(a,-1.5707963267948966,1.5707963267948966);}
  if(state!="AVAILABLE")Require(!lv&&!pv&&!valid);
  const auto& timings=o.at("timingsMs");Require(timings.is_object()&&!timings.as_object().empty()&&timings.as_object().size()<=12);
  for(const auto& item:timings.as_object()){Label(j::value(item.key()));Number(item.value(),0,60000);}
}
void Visualization(const j::value& value){
  const auto& v=Fields(value,{"pathValid","path","detectionsValid","detections"});
  const bool pv=Boolean(v.at("pathValid")),dv=Boolean(v.at("detectionsValid"));
  Require(v.at("path").is_array()&&v.at("path").as_array().size()<=64);
  Require(pv==!v.at("path").as_array().empty());
  for(const auto& p:v.at("path").as_array()){
    Require(p.is_array()&&p.as_array().size()==2);Number(p.as_array()[0],0,1280);Number(p.as_array()[1],0,720);}
  Require(v.at("detections").is_array()&&v.at("detections").as_array().size()<=128);
  Require(dv||v.at("detections").as_array().empty());
  for(const auto& d:v.at("detections").as_array()){
    const auto& row=Fields(d,{"box","score","classId"});const auto& b=row.at("box");
    Require(b.is_array()&&b.as_array().size()==4);const auto& a=b.as_array();
    const auto x1=Number(a[0],0,1280),y1=Number(a[1],0,720),x2=Number(a[2],0,1280),y2=Number(a[3],0,720);
    Require(x1<x2&&y1<y2);Number(row.at("score"),0,1);Require(Integer(row.at("classId"))<=3);
  }
}
j::value FrameReference(const j::object& meta){return j::object{{"frame",meta.at("frame")},{"simulationTimeNs",meta.at("simulationTimeNs")},
  {"sensorSimulationTimeNs",meta.at("sensorSimulationTimeNs")},{"sha256",meta.at("sha256")}};}
}

VisionExchange::VisionExchange(std::string source):source_(std::move(source)){Require(IsCanonicalUuid(source_));}
void VisionExchange::Open(std::string epoch){Require(IsCanonicalUuid(epoch));std::lock_guard lock(mutex_);epoch_=std::move(epoch);records_.clear();
  latest_.clear();visualization_.clear();mark_.clear();producer_epoch_.clear();binding_.clear();sequence_=0;frame_=0;simulation_time_=-1;rate_count_=0;}
void VisionExchange::Close(){std::lock_guard lock(mutex_);epoch_.clear();records_.clear();latest_.clear();visualization_.clear();mark_.clear();facts_.clear();}
void VisionExchange::Snapshot(std::uint64_t frame,std::int64_t ns,double speed){if(ns<0||!std::isfinite(speed)||speed<0||speed>120)return;
  std::lock_guard lock(mutex_);if(!facts_.empty()&&(frame<=facts_.back().frame||ns<=facts_.back().time)){facts_.clear();records_.clear();latest_.clear();visualization_.clear();}
  facts_.push_back({frame,ns,speed});if(facts_.size()>128)facts_.pop_front();}
void VisionExchange::Capture(std::string metadata,Clock::time_point acquired,std::string calibration){
  const auto meta=Parse(metadata).as_object();std::lock_guard lock(mutex_);if(epoch_.empty()||String(meta.at("sourceEpoch"))!=epoch_)return;
  const auto n=Integer(meta.at("frame"));const auto ns=Integer(meta.at("simulationTimeNs"));
  const auto fact=std::find_if(facts_.begin(),facts_.end(),[&](const auto& v){return v.frame==n&&v.time==static_cast<std::int64_t>(ns);});
  j::object dynamics{{"available",fact!=facts_.end()},{"speedMps",fact==facts_.end()?j::value(nullptr):j::value(fact->speed)},
    {"simulationTimeNs",fact==facts_.end()?j::value(nullptr):j::value(ns)}};
  // Geometry and speed limit are deliberately unavailable until a verified
  // physical vehicle profile is supplied. Never borrow upstream constants.
  j::object profile{{"id",nullptr},{"available",false},{"frontAxleToCogM",nullptr},{"speedLimitMps",nullptr}};
  j::object context{{"schemaVersion",1},{"kind","gateway-context"},{"binding",j::object{{"sourceId",source_},{"sourceEpoch",epoch_},
    {"cameraId","front"},{"calibrationId",meta.at("calibrationId")}}},{"frame",FrameReference(meta)},{"dynamics",dynamics},{"vehicleProfile",profile},
    {"calibration",calibration.empty()?j::value(j::object{{"available",false},{"reason","CALIBRATION_UNAVAILABLE"},{"profile",nullptr},{"rawToModel",nullptr},{"resizedToVehicle",nullptr}}):j::parse(calibration)}};
  records_.push_back({j::serialize(context),acquired});if(records_.size()>128)records_.pop_front();
}
std::optional<std::string> VisionExchange::Context(std::string_view source,std::string_view epoch,std::uint64_t frame) const{
  std::lock_guard lock(mutex_);if(epoch_.empty()||source!=source_||epoch!=epoch_)return {};
  for(auto it=records_.rbegin();it!=records_.rend();++it)if(Clock::now()-it->acquired<=std::chrono::seconds(1)){
    auto value=j::parse(it->context).as_object();if(Integer(value.at("frame").as_object().at("frame"))==frame)return it->context;}
  return {};
}
std::string VisionExchange::Publish(std::string_view raw){
  const auto incoming=Parse(raw);j::value value=incoming;std::string visualization;
  if(incoming.is_object()&&incoming.as_object().contains("kind")&&incoming.as_object().at("kind")=="assessment-display"){
    const auto& envelope=Fields(incoming,{"schemaVersion","kind","assessment","visualization"});
    Require(Integer(envelope.at("schemaVersion"))==2);Visualization(envelope.at("visualization"));
    value=envelope.at("assessment");visualization=j::serialize(envelope.at("visualization"));
  }
  Assessment(value);const auto& o=value.as_object();const auto& b=o.at("binding").as_object();
  bool display_valid=false;
  if(!visualization.empty()){const auto v=j::parse(visualization).as_object();display_valid=Boolean(v.at("pathValid"))||Boolean(v.at("detectionsValid"));}
  Require(!display_valid||o.at("state")=="AVAILABLE");
  if(!visualization.empty()&&String(o.at("state"))!="AVAILABLE"){
    const auto v=j::parse(visualization).as_object();Require(!Boolean(v.at("pathValid"))&&!Boolean(v.at("detectionsValid")));}
  const auto& producer=o.at("producer").as_object();const auto& current=o.at("frames").as_array()[1].as_object();
  const auto producer_epoch=String(producer.at("epoch"));const auto sequence=Integer(producer.at("sequence"));const auto semantic=Digest(incoming);
  std::lock_guard lock(mutex_);Require(!epoch_.empty()&&String(b.at("sourceId"))==source_&&String(b.at("sourceEpoch"))==epoch_);
  if(producer_epoch==producer_epoch_&&sequence==sequence_){Require(mark_==semantic);return "IDEMPOTENT";}
  if(producer_epoch==producer_epoch_)Require(sequence>sequence_);
  Require(Integer(current.at("frame"))>frame_&&static_cast<std::int64_t>(Integer(current.at("simulationTimeNs")))>simulation_time_);
  if(!binding_.empty())Require(binding_==Digest(o.at("binding")));
  Clock::time_point capture;
  for(const auto& frame:o.at("frames").as_array()){
    bool matched=false;
    for(const auto& record:records_)if(Clock::now()-record.acquired<=std::chrono::seconds(1)){
      const auto c=j::parse(record.context).as_object();
      if(c.at("frame")==frame&&c.at("binding").as_object().at("calibrationId")==b.at("calibrationId")){
        if(display_valid||Boolean(o.at("lead").as_object().at("valid"))||Boolean(o.at("path").as_object().at("valid"))||Boolean(o.at("plan").as_object().at("valid")))
          Require(Boolean(c.at("calibration").as_object().at("available"))&&c.at("calibration").as_object().at("profile").as_object().at("id")==b.at("calibrationId"));
        if(Boolean(o.at("plan").as_object().at("valid")))Require(Boolean(c.at("dynamics").as_object().at("available"))&&Boolean(c.at("vehicleProfile").as_object().at("available")));
        matched=true;capture=record.acquired;break;}}
    Require(matched);
  }
  const auto now=Clock::now();if(rate_count_==0||now-rate_start_>=std::chrono::seconds(1)){rate_start_=now;rate_count_=0;}
  Require(rate_count_<10);++rate_count_;latest_=j::serialize(value);visualization_=std::move(visualization);received_=capture;mark_=semantic;producer_epoch_=producer_epoch;sequence_=sequence;
  frame_=Integer(current.at("frame"));simulation_time_=static_cast<std::int64_t>(Integer(current.at("simulationTimeNs")));binding_=Digest(o.at("binding"));return "CURRENT";
}
std::optional<std::string> VisionExchange::Latest() const{
  std::lock_guard lock(mutex_);if(epoch_.empty()||latest_.empty()||Clock::now()-received_>std::chrono::seconds(1))return {};return latest_;
}
std::optional<std::string> VisionExchange::Display() const{
  std::lock_guard lock(mutex_);
  if(epoch_.empty()||latest_.empty()||visualization_.empty()||Clock::now()-received_>std::chrono::seconds(1))return {};
  return j::serialize(j::object{{"schemaVersion",2},{"kind","assessment-display"},{"assessment",j::parse(latest_)},{"visualization",j::parse(visualization_)}});
}
std::string VisionExchange::Observation() const{
  std::lock_guard lock(mutex_);
  j::object out{{"schemaVersion",1},{"shadowOnly",true},{"state","UNAVAILABLE"},{"reason","SOURCE_NOT_SELECTED"},
    {"reference",nullptr},{"frame",nullptr},{"cameraFrame",nullptr},{"captureAgeMs",nullptr},{"sequence",nullptr},
    {"perceptionVersion",nullptr},{"assessmentVersion",nullptr},{"modelSet","Three FP32 models"},
    {"lead",nullptr},{"path",nullptr},{"plan",nullptr},{"imageMatched",false}};
  if(epoch_.empty())return j::serialize(out);
  out["reason"]="WAITING_FOR_ANALYSIS";
  if(!records_.empty()){
    const auto current=j::parse(records_.back().context).as_object();
    out["cameraFrame"]=current.at("frame").as_object().at("frame");
    if(!current.at("calibration").as_object().at("available").as_bool())out["reason"]="CALIBRATION_UNAVAILABLE";
  }
  if(latest_.empty())return j::serialize(out);
  const auto age=std::chrono::duration<double,std::milli>(Clock::now()-received_).count();
  if(age>1000){out["reason"]="RESULT_STALE";return j::serialize(out);}
  const auto value=j::parse(latest_).as_object();out["state"]=value.at("state");
  // Arbitrary service labels (including UUID-shaped strings) never become a
  // browser identity side channel. Full associations remain in Latest().
  const auto reason=String(value.at("reason"));
  const std::set<std::string> public_reasons={"CURRENT","WARMING","FIRST_INPUT","CAPTURE_GAP","EPOCH_CHANGED","RECOVERY_AFTER_REGRESSION","INPUT_RECOVERED","CONTEXT_UNAVAILABLE","PERCEPTION_INVALID","ALGORITHM_INVALID","CALIBRATION_UNAVAILABLE","DYNAMICS_UNAVAILABLE","GEOMETRY_UNAVAILABLE","FUSION_INVALID","INPUT_UNAVAILABLE","INCOMPATIBLE","AVAILABLE","SHADOW_PLAN_UNAVAILABLE"};
  out["reason"]=public_reasons.contains(reason)?reason:"ANALYSIS_STATUS";
  out["reference"]="vision-"+mark_.substr(0,24);out["frame"]=frame_;out["sequence"]=sequence_;
  out["captureAgeMs"]=std::round(age*10)/10;
  out["perceptionVersion"]=value.at("input").as_object().at("serviceVersion");out["assessmentVersion"]=value.at("producer").as_object().at("serviceVersion");
  out["lead"]=value.at("lead");auto path=value.at("path").as_object();
  if(path.at("valid").as_bool()){
    const auto& original=path.at("points").as_array();j::array samples;
    const auto count=std::min<std::size_t>(16,original.size());
    for(std::size_t i=0;i<count;++i)samples.push_back(original[(count==1)?0:i*(original.size()-1)/(count-1)]);
    path["points"]=std::move(samples);
  }
  out["path"]=std::move(path);const auto& plan=value.at("plan").as_object();
  out["plan"]=j::object{{"valid",plan.at("valid")},{"accelerationMps2",plan.at("accelerationMps2")},
    {"firstSteeringRadians",plan.at("valid").as_bool()?plan.at("steeringRadians").as_array()[0]:j::value(nullptr)}};
  out["imageMatched"]=!out["cameraFrame"].is_null()&&out["frame"]==out["cameraFrame"];
  const auto encoded=j::serialize(out);Require(encoded.size()<=3072);return encoded;
}
} // namespace carla_ego_runtime
