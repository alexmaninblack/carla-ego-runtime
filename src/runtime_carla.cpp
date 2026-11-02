#include "carla_ego_runtime/chase_camera.hpp"
#include "carla_ego_runtime/gnss.hpp"
#include "carla_ego_runtime/runtime.hpp"
#include "carla_ego_runtime/simulator_control_channel.hpp"
#include "carla_ego_runtime/vehicle_state.hpp"
#include "carla_ego_runtime/vss.hpp"
#if defined(CARLA_EGO_WITH_VISS)
#include "carla_ego_runtime/viss_server.hpp"
#include "carla_ego_runtime/vision_capture.hpp"
#endif

#include <carla/client/Actor.h>
#include <carla/client/ActorAttribute.h>
#include <carla/client/ActorBlueprint.h>
#include <carla/client/ActorList.h>
#include <carla/client/BlueprintLibrary.h>
#include <carla/client/Client.h>
#include <carla/client/Map.h>
#include <carla/client/Sensor.h>
#include <carla/client/ServerSideSensor.h>
#include <carla/client/TimeoutException.h>
#include <carla/client/Vehicle.h>
#include <carla/client/Waypoint.h>
#include <carla/client/World.h>
#include <carla/geom/Location.h>
#include <carla/geom/Rotation.h>
#include <carla/geom/Transform.h>
#include <carla/rpc/Command.h>
#include <carla/sensor/SensorData.h>
#include <carla/sensor/data/GnssMeasurement.h>
#include <carla/sensor/data/Image.h>
#include <carla/trafficmanager/TrafficManager.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace carla_ego_runtime {
namespace {

namespace cc = carla::client;

using WheelRadii =
    std::array<std::optional<double>, kRoadWheelCount>;

volatile std::sig_atomic_t stop_requested = 0;

void RequestStop(int) { stop_requested = 1; }

class OwnedActorGuard {
public:
  explicit OwnedActorGuard(carla::SharedPtr<cc::Actor> actor)
      : actor_(std::move(actor)) {}

  OwnedActorGuard(const OwnedActorGuard &) = delete;
  OwnedActorGuard &operator=(const OwnedActorGuard &) = delete;

  ~OwnedActorGuard() { DestroyNoThrow(); }

  bool Destroy() {
    if (!actor_) {
      return true;
    }
    const auto actor_id = actor_->GetId();
    const bool destroyed = !actor_->IsAlive() || actor_->Destroy();
    if (destroyed) {
      std::cout << "Destroyed runtime-owned ego vehicle id=" << actor_id
                << '\n';
      actor_.reset();
    }
    return destroyed;
  }

private:
  void DestroyNoThrow() noexcept {
    if (!actor_) {
      return;
    }
    try {
      if (!Destroy()) {
        std::cerr << "Failed to destroy runtime-owned ego vehicle id="
                  << actor_->GetId() << '\n';
      }
    } catch (const std::exception &error) {
      std::cerr << "Failed to destroy runtime-owned ego vehicle: "
                << error.what() << '\n';
    } catch (...) {
      std::cerr
          << "Failed to destroy runtime-owned ego vehicle: unknown error\n";
    }
  }

  carla::SharedPtr<cc::Actor> actor_;
};

class WorldSettingsGuard {
public:
  explicit WorldSettingsGuard(cc::World &world)
      : world_(world), original_(world.GetSettings()) {}

  WorldSettingsGuard(const WorldSettingsGuard &) = delete;
  WorldSettingsGuard &operator=(const WorldSettingsGuard &) = delete;

  ~WorldSettingsGuard() { RestoreNoThrow(); }

  void EnableSynchronousMode(double fixed_delta_seconds,
                             std::chrono::milliseconds timeout) {
    auto settings = original_;
    settings.synchronous_mode = true;
    settings.fixed_delta_seconds = fixed_delta_seconds;
    world_.ApplySettings(settings, timeout);
    active_ = true;
  }

  void Restore() {
    if (!active_) {
      return;
    }
    world_.ApplySettings(original_, std::chrono::seconds(10));
    active_ = false;
  }

private:
  void RestoreNoThrow() noexcept {
    try {
      Restore();
    } catch (const std::exception &error) {
      std::cerr << "Failed to restore CARLA world settings: " << error.what()
                << '\n';
    } catch (...) {
      std::cerr << "Failed to restore CARLA world settings: unknown error\n";
    }
  }

  cc::World &world_;
  carla::rpc::EpisodeSettings original_;
  bool active_ = false;
};

class TrafficManagerGuard {
public:
  TrafficManagerGuard(carla::traffic_manager::TrafficManager &traffic_manager,
                      carla::SharedPtr<cc::Vehicle> vehicle)
      : traffic_manager_(traffic_manager), vehicle_(std::move(vehicle)) {
    traffic_manager_.SetSynchronousMode(true);
    traffic_manager_.SetRandomDeviceSeed(42);
    traffic_manager_.SetPercentageSpeedDifference(vehicle_, 35.0f);
    vehicle_->SetAutopilot(true, traffic_manager_.Port());
    active_ = true;
  }

  TrafficManagerGuard(const TrafficManagerGuard &) = delete;
  TrafficManagerGuard &operator=(const TrafficManagerGuard &) = delete;

  ~TrafficManagerGuard() { RestoreNoThrow(); }

  void Restore() {
    if (!active_) {
      return;
    }
    vehicle_->SetAutopilot(false, traffic_manager_.Port());
    traffic_manager_.SetSynchronousMode(false);
    active_ = false;
  }

private:
  void RestoreNoThrow() noexcept {
    try {
      Restore();
    } catch (const std::exception &error) {
      std::cerr << "Failed to restore Traffic Manager state: " << error.what()
                << '\n';
    } catch (...) {
      std::cerr << "Failed to restore Traffic Manager state: unknown error\n";
    }
  }

  carla::traffic_manager::TrafficManager &traffic_manager_;
  carla::SharedPtr<cc::Vehicle> vehicle_;
  bool active_ = false;
};

class OwnedSensorGuard {
public:
  explicit OwnedSensorGuard(carla::SharedPtr<cc::Sensor> sensor)
      : sensor_(std::move(sensor)) {}

  OwnedSensorGuard(const OwnedSensorGuard &) = delete;
  OwnedSensorGuard &operator=(const OwnedSensorGuard &) = delete;

  ~OwnedSensorGuard() { DestroyNoThrow(); }

  bool Destroy() {
    if (!sensor_) {
      return true;
    }
    if (sensor_->IsListening()) {
      sensor_->Stop();
    }
    const auto actor_id = sensor_->GetId();
    const bool destroyed = !sensor_->IsAlive() || sensor_->Destroy();
    if (destroyed) {
      std::cout << "Destroyed runtime-owned sensor id=" << actor_id
                << '\n';
      sensor_.reset();
    }
    return destroyed;
  }

private:
  void DestroyNoThrow() noexcept {
    try {
      if (!Destroy()) {
        std::cerr << "Failed to destroy runtime-owned sensor\n";
      }
    } catch (const std::exception &error) {
      std::cerr << "Failed to destroy runtime-owned sensor: "
                << error.what() << '\n';
    } catch (...) {
      std::cerr
          << "Failed to destroy runtime-owned sensor: unknown error\n";
    }
  }

  carla::SharedPtr<cc::Sensor> sensor_;
};

bool HasRoleName(const cc::Actor &actor, const std::string &role_name) {
  for (const auto &attribute : actor.GetAttributes()) {
    if (attribute.GetId() == "role_name" &&
        attribute.As<std::string>() == role_name) {
      return true;
    }
  }
  return false;
}

carla::SharedPtr<cc::Vehicle> FindEgoVehicle(const cc::World &world,
                                             const std::string &role_name) {
  const auto actors = world.GetActors();
  if (!actors) {
    throw std::runtime_error("CARLA returned no actor list");
  }

  const auto vehicles = actors->Filter("vehicle.*");
  if (!vehicles) {
    throw std::runtime_error("CARLA returned no filtered vehicle list");
  }

  for (const auto &actor : *vehicles) {
    if (actor && HasRoleName(*actor, role_name)) {
      auto vehicle = std::dynamic_pointer_cast<cc::Vehicle>(actor);
      if (!vehicle) {
        throw std::runtime_error("actor with requested role is not a vehicle");
      }
      return vehicle;
    }
  }
  return nullptr;
}

carla::SharedPtr<cc::Vehicle> SpawnEgoVehicle(cc::World &world,
                                              const RuntimeOptions &options) {
  const auto blueprints = world.GetBlueprintLibrary();
  if (!blueprints) {
    throw std::runtime_error("CARLA returned no blueprint library");
  }

  const auto *blueprint_definition = blueprints->Find(options.blueprint_id);
  if (blueprint_definition == nullptr) {
    throw std::runtime_error("vehicle blueprint not found: " +
                             options.blueprint_id);
  }

  auto blueprint = *blueprint_definition;
  if (!blueprint.ContainsAttribute("role_name")) {
    throw std::runtime_error("vehicle blueprint has no role_name attribute: " +
                             options.blueprint_id);
  }
  blueprint.SetAttribute("role_name", options.role_name);

  const auto map = world.GetMap();
  if (!map) {
    throw std::runtime_error("CARLA returned no map");
  }
  const auto &spawn_points = map->GetRecommendedSpawnPoints();
  if (spawn_points.empty()) {
    throw std::runtime_error(
        "current CARLA map has no recommended spawn points");
  }

  const auto first = options.spawn_point_index % spawn_points.size();
  for (std::size_t attempt = 0; attempt < spawn_points.size(); ++attempt) {
    const auto index = (first + attempt) % spawn_points.size();
    auto actor = world.TrySpawnActor(blueprint, spawn_points[index]);
    if (!actor) {
      continue;
    }

    auto vehicle = std::dynamic_pointer_cast<cc::Vehicle>(actor);
    if (!vehicle) {
      actor->Destroy();
      throw std::runtime_error("spawned ego actor is not a CARLA vehicle");
    }
    std::cout << "Spawn point index: " << index << '\n';
    return vehicle;
  }

  throw std::runtime_error("all recommended spawn points are occupied");
}

std::string GenerateRunId() {
  std::random_device random;
  std::ostringstream output;
  output << std::hex << std::setfill('0');
  for (int index = 0; index < 4; ++index) {
    output << std::setw(8) << static_cast<std::uint32_t>(random());
  }
  return output.str();
}

void ConfigureStopSignals() {
  stop_requested = 0;
  std::signal(SIGINT, RequestStop);
  std::signal(SIGTERM, RequestStop);
}

bool ReachedStopCondition(const RuntimeOptions &options,
                          std::uint64_t frame_count,
                          std::chrono::steady_clock::time_point started_at) {
  if (stop_requested != 0) {
    return true;
  }
  if (options.max_frames != 0 && frame_count >= options.max_frames) {
    return true;
  }
  return options.run_seconds != 0 &&
         std::chrono::steady_clock::now() >=
             started_at + std::chrono::seconds(options.run_seconds);
}

CameraPose ChaseCameraPose(const carla::geom::Transform &vehicle_transform) {
  const auto forward = vehicle_transform.GetForwardVector();
  return {
      vehicle_transform.location.x - 8.0f * forward.x,
      vehicle_transform.location.y - 8.0f * forward.y,
      vehicle_transform.location.z + 3.5f,
      -12.0,
      vehicle_transform.rotation.yaw,
      0.0,
  };
}

carla::geom::Transform CarlaTransform(const CameraPose &pose) {
  return {
      carla::geom::Location{static_cast<float>(pose.x),
                            static_cast<float>(pose.y),
                            static_cast<float>(pose.z)},
      carla::geom::Rotation{static_cast<float>(pose.pitch),
                            static_cast<float>(pose.yaw),
                            static_cast<float>(pose.roll)},
  };
}

class SnapshotChaseCamera {
public:
  SnapshotChaseCamera(carla::SharedPtr<cc::Actor> spectator,
                      CameraPose initial_pose, double response,
                      std::uint32_t maximum_update_hz)
      : spectator_(std::move(spectator)), current_(initial_pose),
        response_(response), minimum_update_interval_seconds_(
                                 1.0 / maximum_update_hz) {
    spectator_->SetTransform(CarlaTransform(initial_pose));
  }

  SnapshotChaseCamera(const SnapshotChaseCamera &) = delete;
  SnapshotChaseCamera &operator=(const SnapshotChaseCamera &) = delete;

  void SetFrame(CameraPose pose, double simulation_time_seconds) {
    double elapsed = 0.0;
    if (last_simulation_time_seconds_.has_value()) {
      elapsed = simulation_time_seconds - *last_simulation_time_seconds_;
      if (elapsed + 1e-9 < minimum_update_interval_seconds_) {
        return;
      }
    }
    const double factor = elapsed > 0.0 ? 1.0 - std::exp(-response_ * elapsed)
                                        : 1.0;
    current_ = InterpolateCameraPose(current_, pose, factor);
    spectator_->SetTransform(CarlaTransform(current_));
    last_simulation_time_seconds_ = simulation_time_seconds;
  }

private:
  carla::SharedPtr<cc::Actor> spectator_;
  CameraPose current_;
  double response_;
  double minimum_update_interval_seconds_;
  std::optional<double> last_simulation_time_seconds_;
};

void RunConsoleCommand(cc::Client &client, const std::string &command) {
  const auto responses =
      client.ApplyBatchSync({carla::rpc::Command::ConsoleCommand(command)});
  if (responses.size() != 1 || responses.front().HasError() ||
      responses.front().Get() == 0) {
    const auto detail = responses.size() == 1 && responses.front().HasError()
                            ? ": " + responses.front().GetError().What()
                            : std::string{};
    throw std::runtime_error("Unreal console command failed" + detail);
  }
}

class ExposureOffsetGuard {
public:
  ExposureOffsetGuard(cc::Client &client, double offset) : client_(&client) {
    std::ostringstream command;
    command << "r.ExposureOffset " << std::setprecision(4) << offset;
    RunConsoleCommand(*client_, command.str());
    std::cout << "Scene exposure offset: " << offset << " EV\n";
  }

  ExposureOffsetGuard(const ExposureOffsetGuard &) = delete;
  ExposureOffsetGuard &operator=(const ExposureOffsetGuard &) = delete;

  ~ExposureOffsetGuard() { RestoreNoThrow(); }

  void Restore() {
    if (client_) {
      RunConsoleCommand(*client_, "r.ExposureOffset 0");
      client_ = nullptr;
    }
  }

private:
  void RestoreNoThrow() noexcept {
    try {
      Restore();
    } catch (const std::exception &error) {
      std::cerr << "Failed to restore scene exposure: " << error.what() << '\n';
    }
  }

  cc::Client *client_;
};

std::string FormatSensorTick(double seconds) {
  std::ostringstream output;
  output << std::setprecision(std::numeric_limits<double>::max_digits10)
         << seconds;
  return output.str();
}

carla::SharedPtr<cc::Sensor> SpawnGnssSensor(cc::World &world,
                                             cc::Vehicle &vehicle,
                                             double sensor_tick_seconds) {
  const auto blueprints = world.GetBlueprintLibrary();
  if (!blueprints) {
    throw std::runtime_error("CARLA returned no blueprint library for GNSS");
  }
  const auto *definition = blueprints->Find("sensor.other.gnss");
  if (!definition) {
    throw std::runtime_error("CARLA GNSS blueprint is unavailable");
  }
  auto blueprint = *definition;
  if (!blueprint.ContainsAttribute("sensor_tick")) {
    throw std::runtime_error("CARLA GNSS blueprint has no sensor_tick");
  }
  blueprint.SetAttribute("sensor_tick", FormatSensorTick(sensor_tick_seconds));

  carla::geom::Transform relative_transform{
      carla::geom::Location{0.0f, 0.0f, 2.0f},
      carla::geom::Rotation{0.0f, 0.0f, 0.0f}};
  auto actor = world.SpawnActor(blueprint, relative_transform, &vehicle,
                                carla::rpc::AttachmentType::Rigid);
  auto sensor = std::dynamic_pointer_cast<cc::Sensor>(actor);
  if (!sensor) {
    actor->Destroy();
    throw std::runtime_error("spawned GNSS actor is not a CARLA sensor");
  }
  return sensor;
}

#if defined(CARLA_EGO_WITH_VISS)
VisionGroundFrame VisionGround(const cc::WorldSnapshot& snapshot,cc::Vehicle& vehicle,const cc::Map& map) {
  VisionGroundFrame result;
  try {
    const auto actor=snapshot.Find(vehicle.GetId());if(!actor)return result;
    const auto waypoint=map.GetWaypoint(actor->transform.location);if(!waypoint)return result;
    const auto vector=[](const auto& v){return VisionVector{{v.x,v.y,v.z}};};
    const auto dot=[](const VisionVector& a,const VisionVector& b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];};
    const auto unit=[&](VisionVector v){const auto norm=std::sqrt(dot(v,v));if(!std::isfinite(norm)||norm<1e-9)throw std::runtime_error("plane");for(auto& n:v)n/=norm;return v;};
    const auto pose=[](const auto& t,const VisionVector& offset=VisionVector{}){
      return VisionCarlaWorldToLocal({t.location.x,t.location.y,t.location.z},{t.rotation.pitch,t.rotation.yaw,t.rotation.roll},offset);};
    const auto road=waypoint->GetTransform();const auto road_pose=pose(road);result.normal=unit({road_pose[8],road_pose[9],road_pose[10]});
    if(result.normal[2]<.5)return result;
    const auto parent_pose=pose(actor->transform);auto forward=VisionVector{parent_pose[0],parent_pose[1],parent_pose[2]};const auto off=dot(forward,result.normal);
    for(unsigned i=0;i<3;++i)forward[i]-=off*result.normal[i];result.forward=unit(forward);
    const auto& f=result.forward;const auto& n=result.normal;result.left=unit({f[1]*n[2]-f[2]*n[1],f[2]*n[0]-f[0]*n[2],f[0]*n[1]-f[1]*n[0]});
    const auto base=vector(road.location);const auto location=vector(actor->transform.location);VisionVector displacement{};
    for(unsigned i=0;i<3;++i)displacement[i]=location[i]-base[i];const auto distance=dot(displacement,result.normal);
    for(unsigned i=0;i<3;++i)result.origin[i]=location[i]-distance*result.normal[i];
    // Map geometry is calibration input only. No lanes, object labels or lead
    // ground truth are sent to models. Local LibCarla map reads make no RPC.
    for(const double range:{15.,30.,75.,150.}){
      const auto patch=waypoint->GetNext(range);if(patch.empty()||patch.size()>16)return result;
      for(const auto& point:patch){const auto transform=point->GetTransform();const auto point_pose=pose(transform);const auto normal=unit({point_pose[8],point_pose[9],point_pose[10]});
        const auto p=vector(transform.location);VisionVector delta{};for(unsigned i=0;i<3;++i)delta[i]=p[i]-base[i];
        if(std::abs(dot(delta,result.normal))>.02||std::acos(std::clamp(dot(normal,result.normal),-1.,1.))>.5*3.141592653589793/180.)return result;}
    }
    result.expected_world_to_camera=pose(actor->transform,{1.6,0.,1.5});result.available=true;return result;
  }catch(const std::exception&){return {};}
}
#endif

CarlaVehicleSample CollectSample(const cc::WorldSnapshot &snapshot,
                                 cc::Vehicle &vehicle,
                                 const std::string &run_id,
                                 std::chrono::system_clock::time_point acquired_at,
                                 const WheelRadii &wheel_radii) {
  const auto actor_snapshot = snapshot.Find(vehicle.GetId());
  if (!actor_snapshot.has_value()) {
    throw std::runtime_error(
        "ego vehicle is absent from world snapshot frame " +
        std::to_string(snapshot.GetFrame()));
  }

  auto acceleration_vehicle = actor_snapshot->acceleration;
  actor_snapshot->transform.rotation.InverseRotateVector(acceleration_vehicle);
  const auto telemetry = vehicle.GetTelemetryData();

  CarlaVehicleSample sample;
  sample.run_id = run_id;
  sample.ego_vehicle_id = std::to_string(vehicle.GetId());
  sample.frame_id = static_cast<std::uint64_t>(snapshot.GetFrame());
  sample.simulation_time_s = snapshot.GetTimestamp().elapsed_seconds;
  sample.timestamp_utc = acquired_at;
  sample.velocity_world_mps = {actor_snapshot->velocity.x,
                               actor_snapshot->velocity.y,
                               actor_snapshot->velocity.z};
  sample.acceleration_vehicle_carla_mps2 = {
      acceleration_vehicle.x, acceleration_vehicle.y, acceleration_vehicle.z};
  sample.throttle_command = telemetry.throttle;
  sample.brake_command = telemetry.brake;
  sample.steering_command = telemetry.steer;
  sample.gear = telemetry.gear;
  sample.engine_rpm = telemetry.engine_rpm;
  sample.front_left_wheel_angle_carla_deg =
      vehicle.GetWheelSteerAngle(cc::Vehicle::WheelLocation::FL_Wheel);
  sample.front_right_wheel_angle_carla_deg =
      vehicle.GetWheelSteerAngle(cc::Vehicle::WheelLocation::FR_Wheel);
  const auto available_wheels =
      std::min(telemetry.wheels.size(), sample.wheels.size());
  for (std::size_t index = 0; index < available_wheels; ++index) {
    sample.wheels[index].angular_speed_rad_s = telemetry.wheels[index].omega;
    sample.wheels[index].radius_m = wheel_radii[index];
    sample.wheels[index].lateral_slip_angle_deg =
        telemetry.wheels[index].lat_slip;
    sample.wheels[index].longitudinal_slip =
        telemetry.wheels[index].long_slip;
  }
  return sample;
}

void CollectVehicleState(cc::Client &client, cc::World &world,
                         carla::SharedPtr<cc::Vehicle> vehicle,
                         const RuntimeOptions &options) {
  const auto timeout = std::chrono::milliseconds(options.timeout_ms);
  WorldSettingsGuard settings_guard(world);
  if (options.tick_owner) {
    settings_guard.EnableSynchronousMode(options.fixed_delta_seconds, timeout);
    std::cout << "Synchronous tick owner: yes (fixed delta "
              << options.fixed_delta_seconds << " s)\n";
  } else {
    std::cout << "Synchronous tick owner: no (observing external ticks)\n";
  }

  std::optional<carla::traffic_manager::TrafficManager> traffic_manager;
  std::optional<TrafficManagerGuard> traffic_manager_guard;
  if (options.autopilot) {
    if (!options.tick_owner) {
      throw std::invalid_argument(
          "--autopilot requires this runtime to own simulation ticks");
    }
    traffic_manager.emplace(
        client.GetInstanceTM(options.traffic_manager_port));
    traffic_manager_guard.emplace(*traffic_manager, vehicle);
    std::cout << "Traffic Manager autopilot: enabled (synchronous)\n";
  }

  std::unique_ptr<SnapshotChaseCamera> chase_camera;
  if (options.chase_camera) {
    auto spectator = world.GetSpectator();
    if (!spectator) {
      throw std::runtime_error("CARLA returned no spectator actor");
    }
    chase_camera = std::make_unique<SnapshotChaseCamera>(
        std::move(spectator), ChaseCameraPose(vehicle->GetTransform()),
        options.chase_camera_response, options.chase_camera_update_hz);
    std::cout << "Chase camera: frame-locked snapshot smoothing (maximum "
              << options.chase_camera_update_hz << " Hz, response "
              << options.chase_camera_response << ")\n";
  }

  std::optional<ExposureOffsetGuard> exposure_guard;
  if (options.exposure_offset != 0.0) {
    exposure_guard.emplace(client, options.exposure_offset);
  }

  ConfigureStopSignals();
  const auto started_at = std::chrono::steady_clock::now();
  const auto run_id = options.simulator_run_id.empty()
                          ? GenerateRunId()
                          : options.simulator_run_id;
  std::unique_ptr<SimulatorControlChannel> control_channel;
  if (!options.control_facts_socket_file.empty()) {
    control_channel = std::make_unique<SimulatorControlChannel>(
        SimulatorControlChannelConfig{options.control_facts_socket_file, run_id,
                                      static_cast<std::uint64_t>(vehicle->GetId())});
    std::cout << "Controller facts: private frame-coherent stream handoff enabled\n";
  }
  WheelRadii wheel_radii;
  const auto physics = vehicle->GetPhysicsControl();
  const auto available_wheel_radii =
      std::min(physics.wheels.size(), wheel_radii.size());
  for (std::size_t index = 0; index < available_wheel_radii; ++index) {
    const double radius_m = physics.wheels[index].wheel_radius / 100.0;
    if (std::isfinite(radius_m) && radius_m > 0.0) {
      wheel_radii[index] = radius_m;
    }
  }
  std::cout << "Chaos wheel telemetry: " << available_wheel_radii
            << " configured road wheel(s)\n";
  LatestGnssFixStore gnss_store;
  auto gnss_sensor =
      SpawnGnssSensor(world, *vehicle, options.gnss_sensor_tick_seconds);
  OwnedSensorGuard gnss_guard(gnss_sensor);
  gnss_sensor->Listen([&gnss_store](
                          carla::SharedPtr<carla::sensor::SensorData> data) {
    const auto acquired_at = std::chrono::system_clock::now();
    const auto measurement =
        std::dynamic_pointer_cast<carla::sensor::data::GnssMeasurement>(data);
    if (!measurement) {
      return;
    }
    gnss_store.Publish({static_cast<std::uint64_t>(measurement->GetFrame()),
                        measurement->GetTimestamp(), measurement->GetLatitude(),
                        measurement->GetLongitude(),
                        measurement->GetAltitude(), acquired_at});
  });
  std::cout << "GNSS sensor: enabled (period "
            << options.gnss_sensor_tick_seconds
            << " s, actor id=" << gnss_sensor->GetId() << ")\n";
  LatestVssSignalStore signal_store;
#if defined(CARLA_EGO_WITH_VISS)
  std::shared_ptr<VisionCameraFrames> camera_frames;
  std::shared_ptr<VisionCapture> camera_capture;
  carla::SharedPtr<cc::Map> vision_map;
  std::unique_ptr<OwnedSensorGuard> camera_guard;
  if (!options.vision_camera_source_id.empty()) {
#if defined(CARLA_EGO_VISION_JPEG_APPLE)
    if (!options.viss_enabled || !options.viss_strict_client_authentication)
      throw std::invalid_argument("Vision camera requires the strict Source profile");
    const bool service_profile=options.vision_context_read || options.vision_assessment_publish;
    camera_frames = std::make_shared<VisionCameraFrames>(options.vision_camera_source_id,service_profile);
    if(service_profile)vision_map=world.GetMap();
    camera_capture = std::make_shared<VisionCapture>(camera_frames, EncodeVisionJpeg);
    const auto blueprints = world.GetBlueprintLibrary();
    const auto *definition = blueprints ? blueprints->Find("sensor.camera.rgb") : nullptr;
    if (!definition) throw std::runtime_error("CAMERA_BLUEPRINT_UNAVAILABLE");
    auto blueprint = *definition;
    for (const auto &[name, value] : std::array<std::pair<const char *, const char *>, 4>{{
        {"image_size_x", "1280"}, {"image_size_y", "720"}, {"fov", "50"}, {"sensor_tick", "0.1"}}}) {
      if (!blueprint.ContainsAttribute(name)) throw std::runtime_error("CAMERA_PROFILE_UNAVAILABLE");
      blueprint.SetAttribute(name, value);
    }
    auto actor = world.SpawnActor(blueprint, carla::geom::Transform{
        carla::geom::Location{1.6f, 0.0f, 1.5f}, carla::geom::Rotation{0.0f, 0.0f, 0.0f}},
        vehicle.get(), carla::rpc::AttachmentType::Rigid);
    auto sensor = std::dynamic_pointer_cast<cc::Sensor>(actor);
    if (!sensor) { actor->Destroy(); throw std::runtime_error("CAMERA_SENSOR_INVALID"); }
    camera_guard = std::make_unique<OwnedSensorGuard>(sensor);
    sensor->Listen([weak = std::weak_ptr<VisionCapture>(camera_capture)](carla::SharedPtr<carla::sensor::SensorData> data) {
      const auto capture = weak.lock();
      const auto image = std::dynamic_pointer_cast<carla::sensor::data::Image>(data);
      if (!capture || !image || image->GetWidth() != 1280 || image->GetHeight() != 720 ||
          image->size() != 1280 * 720 || std::abs(image->GetFOVAngle() - 50.0) > 0.01) return;
      VisionMatrix4 pose{};
      try {const auto transform=image->GetSensorTransform();pose=VisionCarlaWorldToLocal(
          {transform.location.x,transform.location.y,transform.location.z},{transform.rotation.pitch,transform.rotation.yaw,transform.rotation.roll});}
      catch(const std::exception&){return;} // Invalid sensor pose cannot refresh pixels.
      capture->Image(image->GetFrame(), image->GetTimestamp(), std::string(
          reinterpret_cast<const char *>(image->data()), image->size() * sizeof(carla::sensor::data::Color)),pose);
    });
    std::cout << "Vision front camera: fixed 720p/FOV50/JPEG85; latest-only, no tick authority\n";
#else
    throw std::runtime_error("CAMERA_ENCODER_UNAVAILABLE");
#endif
  }
  std::unique_ptr<VissServer> viss_server;
  if (options.viss_enabled) {
    VissServerConfig config;
    config.bind_address = options.viss_bind_address;
    config.port = options.viss_port;
    config.certificate_chain_file = options.viss_certificate_chain_file;
    config.private_key_file = options.viss_private_key_file;
    config.development_profile = options.viss_development_profile;
    config.strict_client_authentication =
        options.viss_strict_client_authentication;
    config.client_trust_bundle_file = options.viss_client_trust_bundle_file;
    config.assignment_socket_file = options.viss_assignment_socket_file;
    config.initial_assignment_generation =
        options.viss_initial_assignment_generation;
    config.engineering_dashboard_certificate_sha256 =
        options.viss_engineering_dashboard_certificate_sha256;
    config.qualification_certificate_sha256 =
        options.viss_qualification_certificate_sha256;
    config.max_clients = options.viss_max_clients;
    config.vision_camera = camera_frames;
    config.vision_context_read = options.vision_context_read;
    config.vision_assessment_publish = options.vision_assessment_publish;
    config.max_pending_messages_per_client =
        options.viss_max_pending_messages_per_client;
    config.protocol_limits.max_subscriptions =
        options.viss_max_subscriptions_per_client;
    viss_server = std::make_unique<VissServer>(signal_store, std::move(config));
    viss_server->Start();
    std::cout << "VISS 3.1 endpoint: wss://" << options.viss_bind_address << ':'
              << viss_server->bound_port()
              << " (subprotocol VISSv3, TLS 1.2+)\n";
  }
#else
  if (options.viss_enabled) {
    throw std::runtime_error(
        "this build does not include VISS; reconfigure with "
        "-DCARLA_EGO_WITH_VISS=ON");
  }
#endif
  std::uint64_t frame_count = 0;
  auto next_tick_at = started_at;

  while (!ReachedStopCondition(options, frame_count, started_at)) {
    if (options.tick_owner && options.real_time) {
      next_tick_at +=
          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
              std::chrono::duration<double>(options.fixed_delta_seconds));
      std::this_thread::sleep_until(next_tick_at);
    }
    cc::WorldSnapshot snapshot =
        options.tick_owner ? (world.Tick(timeout), world.GetSnapshot())
                           : world.WaitForTick(timeout);
    // Capture once at acquisition, before RPCs/control matching can wait.
    // Simulation elapsed time is frame identity, not a UTC freshness clock.
    const auto acquired_at = std::chrono::system_clock::now();
    const double simulation_time_s = snapshot.GetTimestamp().elapsed_seconds;
    if (chase_camera) {
      const auto actor_snapshot = snapshot.Find(vehicle->GetId());
      if (!actor_snapshot.has_value()) {
        throw std::runtime_error(
            "ego vehicle is unavailable for chase-camera frame " +
            std::to_string(snapshot.GetFrame()));
      }
      chase_camera->SetFrame(ChaseCameraPose(actor_snapshot->transform),
                             simulation_time_s);
    }
    const auto normalized = NormalizeVehicleSample(
        CollectSample(snapshot, *vehicle, run_id, acquired_at,
                      wheel_radii));
#if defined(CARLA_EGO_WITH_VISS)
    if (camera_capture) {
      camera_frames->exchange()->Snapshot(normalized.frame_id,
          static_cast<std::int64_t>(std::llround(normalized.simulation_time_s*1e9)),normalized.speed_mps);
      camera_capture->Snapshot(snapshot.GetFrame(), simulation_time_s,vision_map?VisionGround(snapshot,*vehicle,*vision_map):VisionGroundFrame{});
    }
#endif
    std::optional<NormalizedGnssFix> normalized_gnss;
    const auto gnss_sample =
        gnss_store.LatestFor(normalized.frame_id, normalized.simulation_time_s,
                             options.gnss_max_age_seconds);
    if (gnss_sample.has_value()) {
      normalized_gnss = NormalizeGnssSample(*gnss_sample);
    }
    std::optional<SimulatorControlFacts> control_facts;
    if (control_channel) {
      control_facts = control_channel->WaitFor(
          {run_id, static_cast<std::uint64_t>(vehicle->GetId()),
           normalized.frame_id, normalized.simulation_time_s});
    }
    auto vss_snapshot =
        ProjectToVss(normalized, normalized_gnss, control_facts);
    if (!signal_store.Publish(std::move(vss_snapshot))) {
      throw std::runtime_error("duplicate or out-of-order CARLA frame " +
                               std::to_string(snapshot.GetFrame()));
    }
#if defined(CARLA_EGO_WITH_VISS)
    if (viss_server) {
      viss_server->NotifySnapshot();
    }
#endif
    ++frame_count;

    if (frame_count == 1 || frame_count % options.log_every_frames == 0) {
      std::cout << "VSS frame=" << normalized.frame_id
                << " simulation_time=" << normalized.simulation_time_s
                << " timestamp=" << signal_store.Latest()->timestamp
                << " speed_kmh=" << normalized.speed_mps * 3.6 << " gnss_frame="
                << (normalized_gnss.has_value()
                        ? std::to_string(normalized_gnss->source_frame_id)
                        : std::string("unavailable"))
                << " points=" << signal_store.Latest()->data_points.size()
                << '\n';
    }
  }

  std::cout << "Published " << signal_store.publish_count()
            << " frame-aligned VSS state update(s); retained snapshots=1\n"
            << "GNSS fixes accepted=" << gnss_store.publish_count()
            << " rejected=" << gnss_store.rejected_count() << '\n';
  if (control_channel) {
    const auto diagnostics = control_channel->diagnostics();
    std::cout << "Controller facts accepted="
              << diagnostics.frames_accepted
              << " matched=" << diagnostics.records_matched
              << " malformed=" << diagnostics.malformed_records
              << " wrong_identity=" << diagnostics.wrong_identity_records
              << " out_of_order="
              << diagnostics.duplicate_or_out_of_order_records
              << " expired=" << diagnostics.expired_records << '\n';
  }
#if defined(CARLA_EGO_WITH_VISS)
  if (camera_guard && !camera_guard->Destroy()) throw std::runtime_error("CAMERA_SENSOR_CLEANUP_FAILED");
  if (camera_capture) camera_capture->Stop();
  if (viss_server) {
    viss_server->Stop();
    const auto metrics = viss_server->metrics();
    std::cout << "VISS connections accepted=" << metrics.accepted_connections
              << " rejected=" << metrics.rejected_connections
              << " requests=" << metrics.requests
              << " protocol_errors=" << metrics.protocol_errors
              << " subscription_events=" << metrics.subscription_events
              << " dropped_events=" << metrics.dropped_subscription_events
              << " coalesced_intervals="
              << metrics.coalesced_subscription_intervals << '\n';
  }
#endif
  if (!gnss_guard.Destroy()) {
    throw std::runtime_error("failed to destroy GNSS sensor");
  }
  if (traffic_manager_guard) {
    traffic_manager_guard->Restore();
  }
  if (exposure_guard) {
    exposure_guard->Restore();
  }
  settings_guard.Restore();
}

} // namespace

int RunRuntime(const RuntimeOptions &options) {
  try {
    std::cout << "Connecting to CARLA at " << options.host << ':'
              << options.port << " (timeout " << options.timeout_ms << " ms)\n"
              << std::flush;

    cc::Client client(options.host, options.port);
    client.SetTimeout(std::chrono::milliseconds(options.timeout_ms));

    const auto client_version = client.GetClientVersion();
    const auto server_version = client.GetServerVersion();
    std::cout << "LibCarla client version: " << client_version << '\n'
              << "CARLA server version:   " << server_version << '\n';

    if (client_version != server_version) {
      const auto message =
          "LibCarla/server version mismatch: " + client_version + " vs " +
          server_version;
      if (options.require_matching_versions) {
        throw std::runtime_error(message);
      }
      std::cerr << "Warning: " << message << '\n';
    }

    auto world = client.GetWorld();
    const auto map = world.GetMap();
    if (!map) {
      throw std::runtime_error("CARLA returned no current map");
    }
    std::cout << "Current map: " << map->GetName() << '\n' << std::flush;

    // A newly connected observer has not necessarily received its first
    // episode-state stream packet yet. Wait for one externally owned tick so
    // actors spawned by the control source are discoverable.
    if (!options.tick_owner) {
      const auto initial_snapshot =
          world.WaitForTick(std::chrono::milliseconds(options.timeout_ms));
      std::cout << "Observer synchronized at frame "
                << initial_snapshot.GetFrame() << '\n';
    }

    auto ego_vehicle = FindEgoVehicle(world, options.role_name);
    std::optional<OwnedActorGuard> owned_actor;
    if (ego_vehicle) {
      std::cout << "Selected existing ego vehicle";
    } else {
      if (!options.spawn_if_missing) {
        throw std::runtime_error("no vehicle with role_name='" +
                                 options.role_name + "' was found");
      }
      ego_vehicle = SpawnEgoVehicle(world, options);
      owned_actor.emplace(ego_vehicle);
      std::cout << "Spawned runtime-owned ego vehicle";
    }

    std::cout << " id=" << ego_vehicle->GetId()
              << " type=" << ego_vehicle->GetTypeId()
              << " role_name=" << options.role_name << '\n';

    CollectVehicleState(client, world, ego_vehicle, options);

    if (owned_actor && !owned_actor->Destroy()) {
      return 4;
    }
    return 0;
  } catch (const cc::TimeoutException &error) {
    std::cerr << "CARLA connection timed out: " << error.what() << '\n';
    return 3;
  } catch (const std::exception &error) {
    std::cerr << "CARLA runtime error: " << error.what() << '\n';
    return 4;
  }
}

} // namespace carla_ego_runtime
