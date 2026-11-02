// SPDX-FileCopyrightText: 2026 maninblack
// SPDX-License-Identifier: MIT
#include "carla_ego_runtime/vision_calibration.hpp"
#include <boost/json.hpp>
#include <openssl/sha.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace carla_ego_runtime {
namespace {
namespace j=boost::json;
using Matrix=std::array<VisionVector,3>;
// Numeric model-view data from the pinned upstream conversion script. Match
// its np.float32 representation; this is NOT its example OpenLane ground H.
const Matrix model_view{{
  {static_cast<double>(.00209514907f),static_cast<double>(-.000941721466f),static_cast<double>(-9.24906396f)},
  {static_cast<double>(.00662758637f),static_cast<double>(-.000352940531f),static_cast<double>(-3.33396502f)},
  {static_cast<double>(.000120077371f),static_cast<double>(-.00411343505f),1.}}};
void Require(bool ok){if(!ok)throw std::invalid_argument("CALIBRATION_UNAVAILABLE");}
double Dot(const VisionVector& a,const VisionVector& b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
Matrix Inverse(const Matrix& m){
  std::array<std::array<double,6>,3> a{};
  for(unsigned i=0;i<3;++i){for(unsigned k=0;k<3;++k){Require(std::isfinite(m[i][k]));a[i][k]=m[i][k];}a[i][i+3]=1.;}
  for(unsigned i=0;i<3;++i){unsigned p=i;for(unsigned k=i+1;k<3;++k)if(std::abs(a[k][i])>std::abs(a[p][i]))p=k;
    Require(std::abs(a[p][i])>1e-12);std::swap(a[i],a[p]);const auto divisor=a[i][i];for(auto& v:a[i])v/=divisor;
    for(unsigned k=0;k<3;++k)if(k!=i){const auto factor=a[k][i];for(unsigned n=0;n<6;++n)a[k][n]-=factor*a[i][n];}}
  Matrix result{};for(unsigned i=0;i<3;++i)for(unsigned k=0;k<3;++k)result[i][k]=a[i][k+3];return result;
}
j::array Json(const Matrix& matrix){j::array out;for(const auto& row:matrix)out.emplace_back(j::array{row[0],row[1],row[2]});return out;}
std::string Document(){return j::serialize(j::object{
  {"schemaVersion",1},{"profile","carla-forward-720p-fov50-v1"},{"scope","PLANAR_REFERENCE_ONLY"},
  {"camera",j::object{{"width",1280},{"height",720},{"horizontalFovDegrees",50.},{"mountTranslationMetres",j::array{1.6,0.,1.5}},{"mountRotationDegrees",j::array{0.,0.,0.}}}},
  {"modelViewToVehicle",Json(model_view)},
  {"projection",j::object{{"algorithm","CARLA_PINHOLE_LOCAL_PLANAR_V1"},{"coordinates","forward-metres-left-positive"},{"maximumPlaneResidualMetres",.02},
    {"maximumNormalAngleDegrees",.5},{"referenceDistancesMetres",j::array{15,30,75,150}}}},
  {"origin",j::object{{"repository","https://github.com/autowarefoundation/vision_pilot"},{"revision","e7e5c614832f175f1f9f10a0d0c0df2559ff2c38"},
    {"path","VisionPilot/scripts/find_homography_C_matrix.py"},{"sha256","8998abb376ef213bb0c826b4836e983a5102b06ae8f10932b933c970b3b5b9af"}}}});}
std::string Digest(const std::string& raw){std::array<unsigned char,SHA256_DIGEST_LENGTH> bytes{};
  SHA256(reinterpret_cast<const unsigned char*>(raw.data()),raw.size(),bytes.data());std::string out;constexpr auto hex="0123456789abcdef";
  for(auto byte:bytes){out+=hex[byte>>4];out+=hex[byte&15];}return out;}
std::string Missing(const char* reason){return j::serialize(j::object{{"available",false},{"reason",reason},{"profile",nullptr},{"rawToModel",nullptr},{"resizedToVehicle",nullptr}});}
}
std::string VisionCalibrationId(){static const auto id=Digest(Document());return id;}
std::string VisionCalibrationProfile(){static const auto profile=j::serialize(j::object{{"id",VisionCalibrationId()},{"document",Document()}});return profile;}
VisionMatrix4 VisionCarlaWorldToLocal(const VisionVector& location,const VisionVector& rotation,const VisionVector& offset){
  for(const auto& v:{location,rotation,offset})for(auto n:v)Require(std::isfinite(n));
  constexpr double radians=3.14159265358979323846/180.;
  const auto p=rotation[0]*radians,y=rotation[1]*radians,r=rotation[2]*radians;
  const auto sp=std::sin(p),cp=std::cos(p),sy=std::sin(y),cy=std::cos(y),sr=std::sin(r),cr=std::cos(r);
  // Columns: Unreal forward, right, up. This is the physical server pose,
  // not a change to the generic SDK or any Main vehicle/control calculations.
  const Matrix basis{{{cp*cy,cy*sp*sr-sy*cr,-cy*sp*cr-sy*sr},
                      {cp*sy,sy*sp*sr+cy*cr,-sy*sp*cr+cy*sr},
                      {sp,-cp*sr,cp*cr}}};
  VisionVector origin=location;
  for(unsigned i=0;i<3;++i)for(unsigned k=0;k<3;++k)origin[i]+=basis[i][k]*offset[k];
  VisionMatrix4 inverse{};inverse[15]=1.;
  for(unsigned i=0;i<3;++i){for(unsigned k=0;k<3;++k){inverse[4*i+k]=basis[k][i];inverse[4*i+3]-=basis[k][i]*origin[k];}}
  return inverse;
}
std::string VisionFrameCalibration(const VisionGroundFrame& ground,const VisionMatrix4& camera){
  if(!ground.available)return Missing("PLANE_UNAVAILABLE");
  try{
    for(unsigned i=0;i<16;++i){Require(std::isfinite(camera[i])&&std::isfinite(ground.expected_world_to_camera[i]));
      if(std::abs(camera[i]-ground.expected_world_to_camera[i])>.001)return Missing("MOUNT_INCOMPATIBLE");}
    for(auto value:ground.origin)Require(std::isfinite(value));
    for(const auto& axis:{ground.forward,ground.left,ground.normal})Require(std::abs(Dot(axis,axis)-1.)<1e-6);
    Require(std::abs(Dot(ground.forward,ground.left))<1e-6&&std::abs(Dot(ground.forward,ground.normal))<1e-6&&std::abs(Dot(ground.left,ground.normal))<1e-6);
    // Camera local axes are UE forward/right/up. Ground is forward/left metres.
    Matrix columns{};
    for(unsigned i=0;i<3;++i)for(unsigned k=0;k<3;++k){const auto& v=k==0?ground.forward:k==1?ground.left:ground.origin;
      columns[i][k]=camera[4*i]*v[0]+camera[4*i+1]*v[1]+camera[4*i+2]*v[2]+(k==2?camera[4*i+3]:0.);}
    const auto focal=1280./(2*std::tan(50.*3.141592653589793/360.));Matrix ground_to_image{};
    for(unsigned k=0;k<3;++k){ground_to_image[0][k]=focal*columns[1][k]+640.*columns[0][k];
      ground_to_image[1][k]=-focal*columns[2][k]+360.*columns[0][k];ground_to_image[2][k]=columns[0][k];}
    // The expected rigid camera has positive ground clearance; a plane through
    // or above its pinhole is not a usable reference.
    const VisionVector camera_position{{-(camera[0]*camera[3]+camera[4]*camera[7]+camera[8]*camera[11]),
      -(camera[1]*camera[3]+camera[5]*camera[7]+camera[9]*camera[11]),-(camera[2]*camera[3]+camera[6]*camera[7]+camera[10]*camera[11])}};
    VisionVector delta{};for(unsigned i=0;i<3;++i)delta[i]=camera_position[i]-ground.origin[i];Require(Dot(delta,ground.normal)>.1&&Dot(delta,ground.normal)<10.);
    const auto h=Inverse(ground_to_image),v=Inverse(model_view);Matrix mapping{},resized{};
    for(unsigned i=0;i<3;++i)for(unsigned k=0;k<3;++k)for(unsigned n=0;n<3;++n)mapping[i][k]+=v[i][n]*h[n][k];
    // Exact inverse of AS/ASp's 80-pixel top crop and 1280x640 -> 1024x512 resize.
    const Matrix unresize{{{1.25,0.,0.},{0.,1.25,80.},{0.,0.,1.}}};
    for(unsigned i=0;i<3;++i)for(unsigned k=0;k<3;++k)for(unsigned n=0;n<3;++n)resized[i][k]+=h[i][n]*unresize[n][k];
    Inverse(mapping);Inverse(resized);
    return j::serialize(j::object{{"available",true},{"reason","CURRENT"},{"profile",j::parse(VisionCalibrationProfile())},{"rawToModel",Json(mapping)},{"resizedToVehicle",Json(resized)}});
  }catch(const std::exception&){return Missing("CALIBRATION_GEOMETRY_INVALID");}
}
} // namespace carla_ego_runtime
