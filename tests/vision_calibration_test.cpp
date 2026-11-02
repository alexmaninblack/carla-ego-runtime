// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_calibration.hpp"
#include <boost/json.hpp>
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace carla_ego_runtime;
namespace j=boost::json;
void Check(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
double Number(const j::value& v){return v.is_double()?v.as_double():static_cast<double>(v.as_int64());}
std::array<double,2> Project(const j::array& m,std::array<double,2> point){std::array<double,3> v{};
  for(unsigned i=0;i<3;++i)v[i]=Number(m[i].as_array()[0])*point[0]+Number(m[i].as_array()[1])*point[1]+Number(m[i].as_array()[2]);
  Check(std::abs(v[2])>1e-12,"undefined unit projection");return {v[0]/v[2],v[1]/v[2]};}
int main(int argc,char** argv){try{
  if(argc==2&&std::string(argv[1])=="--profile"){std::cout<<VisionCalibrationProfile()<<'\n';return 0;}
  // Same-snapshot rigid sensor/vehicle values measured on the M4 server. The
  // old SDK composition missed this mount by 57.86 mm. No tolerance is widened.
  const VisionVector parent_location{12.,23.,1.};
  const VisionVector rotation{-.288323312997818,.323201447725296,-1.0216959714889526};
  const VisionVector measured_offset{1.6076526641845703,-.017669677734375,1.4916910538449883};
  const auto rigid=VisionCarlaWorldToLocal(parent_location,rotation,{1.6,0.,1.5});
  VisionVector actual_location{};for(unsigned i=0;i<3;++i)actual_location[i]=parent_location[i]+measured_offset[i];
  const auto measured=VisionCarlaWorldToLocal(actual_location,rotation);
  for(unsigned i=0;i<16;++i)Check(std::abs(rigid[i]-measured[i])<.00002,"physical Unreal rigid attachment regression");
  for(const VisionVector angles:{VisionVector{1.,31.,2.},VisionVector{-4.,-170.,3.},VisionVector{0.,0.,0.}}){
    const auto transform=VisionCarlaWorldToLocal(parent_location,angles);
    for(unsigned i=0;i<3;++i)for(unsigned k=0;k<3;++k){double dot=0.;for(unsigned n=0;n<3;++n)dot+=transform[4*i+n]*transform[4*k+n];
      Check(std::abs(dot-(i==k?1.:0.))<1e-12,"Unreal basis remains orthonormal");}
    for(unsigned i=0;i<3;++i){double local=transform[4*i+3];for(unsigned k=0;k<3;++k)local+=transform[4*i+k]*parent_location[k];
      Check(std::abs(local)<1e-12,"measured camera origin maps to pinhole");}
  }
  VisionGroundFrame ground;ground.available=true;ground.origin={0.,0.,0.};ground.forward={1.,0.,0.};ground.left={0.,-1.,0.};ground.normal={0.,0.,1.};
  ground.expected_world_to_camera={1.,0.,0.,-1.6,0.,1.,0.,0.,0.,0.,1.,-1.5,0.,0.,0.,1.};
  auto camera=ground.expected_world_to_camera;const auto value=j::parse(VisionFrameCalibration(ground,camera)).as_object();
  Check(value.at("available").as_bool(),"real declared pinhole/plane available");
  const auto envelope=value.at("profile").as_object();Check(std::string(envelope.at("id").as_string())==VisionCalibrationId(),"entire profile identity");
  const auto profile=j::parse(envelope.at("document").as_string()).as_object();
  const auto& mapping=value.at("rawToModel").as_array();const auto& model=profile.at("modelViewToVehicle").as_array();
  const auto focal=1280./(2*std::tan(50.*3.141592653589793/360.));
  for(const auto point:{std::array<double,2>{15.,5.},{150.,5.},{15.,-5.},{150.,-5.}}){
    const auto x=point[0]-1.6;const std::array<double,2> image{640.-focal*point[1]/x,360.+focal*1.5/x};
    const auto restored=Project(model,Project(mapping,image));Check(std::hypot(restored[0]-point[0],restored[1]-point[1])<1e-6,"actual raw->model->vehicle round trip");}
  for(const auto point:{std::array<double,2>{15.,5.},{150.,-5.}}){
    const auto x=point[0]-1.6;const std::array<double,2> resized{(640.-focal*point[1]/x)/1.25,(360.+focal*1.5/x-80.)/1.25};
    const auto restored=Project(value.at("resizedToVehicle").as_array(),resized);
    Check(std::hypot(restored[0]-point[0],restored[1]-point[1])<1e-6,"AutoSteer/AutoSpeed use their own resized-pixel ground transform");}
  auto wrong=camera;wrong[3]+=.1;Check(!j::parse(VisionFrameCalibration(ground,wrong)).as_object().at("available").as_bool(),"changed mount unavailable");
  ground.available=false;Check(!j::parse(VisionFrameCalibration(ground,camera)).as_object().at("available").as_bool(),"missing plane unavailable");
  ground.available=true;ground.normal={0.,0.,0.};Check(!j::parse(VisionFrameCalibration(ground,camera)).as_object().at("available").as_bool(),"invalid basis unavailable");
  std::cout<<"Vision profile identity, per-frame geometry, bounds and planar roundtrip units: PASS\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
