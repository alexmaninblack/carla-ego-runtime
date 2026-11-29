#include "carla_ego_runtime/vss.hpp"

#include <chrono>
#include <array>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <utility>

namespace carla_ego_runtime {
namespace {

constexpr std::string_view kProfileVersion = "0.2";
constexpr double kRadiansToDegrees =
    180.0 / 3.141592653589793238462643383279502884;

struct WheelPaths {
  std::string_view angular_speed;
  std::string_view linear_speed;
  std::string_view lateral_slip_angle;
  std::string_view longitudinal_slip;
};

constexpr std::array<WheelPaths, kRoadWheelCount> kWheelPaths{{
    {"Vehicle.Chassis.Axle.Row1.Wheel.Left.AngularSpeed",
     "Vehicle.Chassis.Axle.Row1.Wheel.Left.Speed",
     "Vehicle.CarlaSimulation.ChaosWheel.Row1.Left.LateralSlipAngle",
     "Vehicle.CarlaSimulation.ChaosWheel.Row1.Left.LongitudinalSlip"},
    {"Vehicle.Chassis.Axle.Row1.Wheel.Right.AngularSpeed",
     "Vehicle.Chassis.Axle.Row1.Wheel.Right.Speed",
     "Vehicle.CarlaSimulation.ChaosWheel.Row1.Right.LateralSlipAngle",
     "Vehicle.CarlaSimulation.ChaosWheel.Row1.Right.LongitudinalSlip"},
    {"Vehicle.Chassis.Axle.Row2.Wheel.Left.AngularSpeed",
     "Vehicle.Chassis.Axle.Row2.Wheel.Left.Speed",
     "Vehicle.CarlaSimulation.ChaosWheel.Row2.Left.LateralSlipAngle",
     "Vehicle.CarlaSimulation.ChaosWheel.Row2.Left.LongitudinalSlip"},
    {"Vehicle.Chassis.Axle.Row2.Wheel.Right.AngularSpeed",
     "Vehicle.Chassis.Axle.Row2.Wheel.Right.Speed",
     "Vehicle.CarlaSimulation.ChaosWheel.Row2.Right.LateralSlipAngle",
     "Vehicle.CarlaSimulation.ChaosWheel.Row2.Right.LongitudinalSlip"},
}};

void Add(VssSnapshot &snapshot, std::string path, VssValue value) {
  snapshot.data_points.push_back(
      {std::move(path), std::move(value), snapshot.timestamp});
}

void AddAt(VssSnapshot &snapshot, std::string path, VssValue value,
           std::chrono::system_clock::time_point timestamp_utc) {
  snapshot.data_points.push_back({std::move(path), std::move(value),
                                  FormatIso8601Utc(timestamp_utc)});
}

std::optional<std::string_view> DriveModeName(SimulatorDriveMode mode) {
  switch (mode) {
    case SimulatorDriveMode::kSafeStop:
      return std::string_view{"SAFE_STOP"};
    case SimulatorDriveMode::kScenario:
      return std::string_view{"SCENARIO"};
    case SimulatorDriveMode::kManual:
      return std::string_view{"MANUAL"};
    case SimulatorDriveMode::kAutopilot:
      return std::string_view{"AUTOPILOT"};
  }
  return std::nullopt;
}

std::optional<std::string_view>
TransitionStateName(SimulatorTransitionState state) {
  switch (state) {
    case SimulatorTransitionState::kStable:
      return std::string_view{"STABLE"};
    case SimulatorTransitionState::kPreparing:
      return std::string_view{"PREPARING"};
    case SimulatorTransitionState::kFailed:
      return std::string_view{"FAILED"};
  }
  return std::nullopt;
}

}  // namespace

std::string FormatIso8601Utc(
    std::chrono::system_clock::time_point timestamp_utc) {
  const auto milliseconds =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          timestamp_utc.time_since_epoch());
  auto seconds = std::chrono::duration_cast<std::chrono::seconds>(milliseconds);
  auto remainder = milliseconds -
                   std::chrono::duration_cast<std::chrono::milliseconds>(seconds);
  if (remainder.count() < 0) {
    seconds -= std::chrono::seconds(1);
    remainder += std::chrono::milliseconds(1000);
  }

  const std::time_t time = static_cast<std::time_t>(seconds.count());
  std::tm utc{};
#if defined(_WIN32)
  gmtime_s(&utc, &time);
#else
  gmtime_r(&time, &utc);
#endif
  std::ostringstream output;
  output << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S") << '.'
         << std::setfill('0') << std::setw(3) << remainder.count() << 'Z';
  return output.str();
}

VssSnapshot ProjectToVss(
    const NormalizedVehicleState &state,
    const std::optional<NormalizedGnssFix> &gnss_fix,
    const std::optional<SimulatorControlFacts> &control_facts) {
  VssSnapshot snapshot;
  snapshot.frame_id = state.frame_id;
  snapshot.simulation_time_s = state.simulation_time_s;
  snapshot.timestamp = FormatIso8601Utc(state.timestamp_utc);

  Add(snapshot, "Vehicle.Speed", state.speed_mps * 3.6);
  Add(snapshot, "Vehicle.Acceleration.Longitudinal",
      state.acceleration_iso_mps2.x);
  Add(snapshot, "Vehicle.Acceleration.Lateral",
      state.acceleration_iso_mps2.y);
  Add(snapshot, "Vehicle.Acceleration.Vertical",
      state.acceleration_iso_mps2.z);
  Add(snapshot, "Vehicle.Chassis.Accelerator.PedalPosition",
      static_cast<std::uint64_t>(std::lround(state.throttle_command * 100.0)));
  Add(snapshot, "Vehicle.Chassis.Brake.PedalPosition",
      static_cast<std::uint64_t>(std::lround(state.brake_command * 100.0)));
  if (state.equivalent_front_axle_angle_iso_deg.has_value()) {
    Add(snapshot, "Vehicle.Chassis.Axle.Row1.SteeringAngle",
        *state.equivalent_front_axle_angle_iso_deg);
  }
  Add(snapshot, "Vehicle.Powertrain.Transmission.CurrentGear",
      static_cast<std::int64_t>(state.gear));
  if (state.engine_rpm.has_value()) {
    Add(snapshot, "Vehicle.Powertrain.CombustionEngine.Speed",
        *state.engine_rpm);
  }
  for (std::size_t index = 0; index < state.wheels.size(); ++index) {
    const auto &wheel = state.wheels[index];
    const auto &paths = kWheelPaths[index];
    if (wheel.angular_speed_rad_s.has_value()) {
      Add(snapshot, std::string(paths.angular_speed),
          *wheel.angular_speed_rad_s * kRadiansToDegrees);
    }
    if (wheel.speed_kmh.has_value()) {
      Add(snapshot, std::string(paths.linear_speed), *wheel.speed_kmh);
    }
    if (wheel.lateral_slip_angle_deg.has_value()) {
      Add(snapshot, std::string(paths.lateral_slip_angle),
          *wheel.lateral_slip_angle_deg);
    }
    if (wheel.longitudinal_slip.has_value()) {
      Add(snapshot, std::string(paths.longitudinal_slip),
          *wheel.longitudinal_slip);
    }
  }
  Add(snapshot, "Vehicle.CarlaSimulation.ProfileVersion",
      std::string(kProfileVersion));
  Add(snapshot, "Vehicle.CarlaSimulation.RunId", state.run_id);
  Add(snapshot, "Vehicle.CarlaSimulation.EgoVehicleId",
      state.ego_vehicle_id);
  Add(snapshot, "Vehicle.CarlaSimulation.FrameId", state.frame_id);
  Add(snapshot, "Vehicle.CarlaSimulation.SimulationTime",
      state.simulation_time_s);
  if (control_facts.has_value() &&
      control_facts->source_frame_id == state.frame_id) {
    const bool safe_stop_park =
        control_facts->active_mode == SimulatorDriveMode::kSafeStop &&
        control_facts->selected_gear == 126;
    if (control_facts->selected_gear &&
        (control_facts->active_mode == SimulatorDriveMode::kManual ||
         safe_stop_park)) {
      Add(snapshot, "Vehicle.Powertrain.Transmission.SelectedGear",
          static_cast<std::int64_t>(*control_facts->selected_gear));
    }
    const auto drive_mode = DriveModeName(control_facts->active_mode);
    const auto transition_state =
        TransitionStateName(control_facts->transition_state);
    if (drive_mode.has_value() && transition_state.has_value()) {
      Add(snapshot, "Vehicle.CarlaSimulation.Control.ActiveMode",
          std::string(*drive_mode));
      Add(snapshot, "Vehicle.CarlaSimulation.Control.TransitionState",
          std::string(*transition_state));
      Add(snapshot, "Vehicle.CarlaSimulation.Control.Generation",
          control_facts->control_generation);
      Add(snapshot, "Vehicle.CarlaSimulation.Reset.Generation",
          control_facts->reset_generation);
      Add(snapshot, "Vehicle.CarlaSimulation.Reset.InProgress",
          control_facts->reset_in_progress);
      Add(snapshot, "Vehicle.CarlaSimulation.Reset.Discontinuity",
          control_facts->reset_discontinuity);
    }
  }
  if (gnss_fix.has_value()) {
    AddAt(snapshot, "Vehicle.CurrentLocation.Latitude",
          gnss_fix->latitude_deg, gnss_fix->timestamp_utc);
    AddAt(snapshot, "Vehicle.CurrentLocation.Longitude",
          gnss_fix->longitude_deg, gnss_fix->timestamp_utc);
    AddAt(snapshot, "Vehicle.CurrentLocation.Altitude", gnss_fix->altitude_m,
          gnss_fix->timestamp_utc);
    AddAt(snapshot, "Vehicle.CarlaSimulation.GnssFrameId",
          gnss_fix->source_frame_id, gnss_fix->timestamp_utc);
    AddAt(snapshot, "Vehicle.CarlaSimulation.GnssSimulationTime",
          gnss_fix->source_simulation_time_s, gnss_fix->timestamp_utc);
  }
  return snapshot;
}

bool LatestVssSignalStore::Publish(VssSnapshot snapshot) {
  std::scoped_lock lock(mutex_);
  if (latest_.has_value() && snapshot.frame_id <= latest_->frame_id) {
    return false;
  }
  latest_ = std::move(snapshot);
  ++publish_count_;
  return true;
}

std::optional<VssSnapshot> LatestVssSignalStore::Latest() const {
  std::scoped_lock lock(mutex_);
  return latest_;
}

std::uint64_t LatestVssSignalStore::publish_count() const {
  std::scoped_lock lock(mutex_);
  return publish_count_;
}

}  // namespace carla_ego_runtime
