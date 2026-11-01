#include "carla_ego_runtime/runtime_options.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void Check(bool condition, const std::string &message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

template <typename Callable>
void CheckThrows(Callable callable, const std::string &message) {
  try {
    callable();
    Check(false, message);
  } catch (const std::exception &) {
  }
}

} // namespace

int main() {
  using carla_ego_runtime::Command;
  using carla_ego_runtime::ParseCommandLine;

  const auto defaults = ParseCommandLine({});
  Check(defaults.command == Command::kRun, "default command is run");
  Check(defaults.options.host == "127.0.0.1", "default host");
  Check(defaults.options.port == 2000, "default port");
  Check(defaults.options.traffic_manager_port == 8000,
        "default Traffic Manager port");
  Check(defaults.options.role_name == "hero", "default role");
  Check(defaults.options.max_frames == 1, "one telemetry frame by default");
  Check(defaults.options.fixed_delta_seconds == 0.05, "default fixed delta");
  Check(defaults.options.gnss_sensor_tick_seconds == 0.1,
        "default GNSS measurement period");
  Check(defaults.options.gnss_max_age_seconds == 0.25,
        "default GNSS freshness threshold");
  Check(defaults.options.log_every_frames == 1, "log every frame by default");
  Check(!defaults.options.viss_enabled, "VISS endpoint disabled by default");
  Check(defaults.options.vision_camera_source_id.empty(), "camera media absent from default/Main");
  Check(!defaults.options.vision_context_read && !defaults.options.vision_assessment_publish,"no implicit exchange scopes on Main");
  CheckThrows([] {ParseCommandLine({"--vision-context-read"});},"context scope needs selected Vision Source");
  CheckThrows([] {ParseCommandLine({"--vision-assessment-publish"});},"result scope needs selected Vision Source");
  CheckThrows([] { ParseCommandLine({"--vision-camera-source-id", "11111111-2222-4333-8444-555555555555"}); },
              "camera media requires enrolled strict Source");
  CheckThrows([] { ParseCommandLine({"--vision-camera-source-id", "BAD"}); }, "camera Source ID must be canonical");
  Check(defaults.options.viss_bind_address == "127.0.0.1",
        "default VISS bind address is loopback");
  Check(defaults.options.viss_port == 6443, "default VISS port");
  Check(defaults.options.viss_max_clients == 8, "default VISS client cap");
  Check(!defaults.options.viss_strict_client_authentication,
        "strict VISS client authentication disabled by default");
  Check(!defaults.options.viss_development_profile,
        "development VISS profile disabled by default");
  Check(defaults.options.tick_owner, "tick ownership enabled by default");
  Check(defaults.options.spawn_if_missing, "spawning enabled by default");
  Check(defaults.options.require_matching_versions,
        "version match required by default");
  Check(!defaults.options.real_time, "real-time pacing disabled by default");
  Check(!defaults.options.autopilot, "autopilot disabled by default");
  Check(!defaults.options.chase_camera, "chase camera disabled by default");
  Check(defaults.options.chase_camera_response == 10.0,
        "default chase camera response");
  Check(defaults.options.chase_camera_update_hz == 60,
        "default chase camera update rate");
  Check(defaults.options.exposure_offset == 0.0, "default exposure offset");

  const auto custom =
      ParseCommandLine({"--host",
                        "carla.local",
                        "--port",
                        "2100",
                        "--traffic-manager-port",
                        "8100",
                        "--timeout-ms",
                        "5000",
                        "--role-name",
                        "ego",
                        "--blueprint",
                        "vehicle.tesla.model3",
                        "--spawn-point-index",
                        "7",
                        "--run-seconds",
                        "15",
                        "--max-frames",
                        "42",
                        "--fixed-delta-seconds",
                        "0.1",
                        "--gnss-sensor-tick-seconds",
                        "0.2",
                        "--gnss-max-age-seconds",
                        "0.6",
                        "--log-every-frames",
                        "10",
                        "--viss",
                        "--viss-bind-address",
                        "0.0.0.0",
                        "--viss-port",
                        "7443",
                        "--viss-cert",
                        "server.pem",
                        "--viss-key",
                        "server-key.pem",
                        "--viss-strict-client-auth",
                        "--viss-client-ca",
                        "client-ca.pem",
                        "--viss-assignment-socket",
                        "/tmp/viss-assignment.sock",
                        "--viss-assignment-generation",
                        "17",
                        "--viss-dashboard-certificate-sha256",
                        std::string(64, 'a'),
                        "--viss-qualification-certificate-sha256",
                        std::string(64, 'b'),
                        "--viss-max-clients",
                        "4",
                        "--viss-max-subscriptions",
                        "6",
                        "--viss-max-pending-messages",
                        "3",
                        "--observe-ticks",
                        "--real-time",
                        "--autopilot",
                        "--chase-camera",
                        "--chase-camera-response",
                        "8.5",
                        "--chase-camera-update-hz",
                        "90",
                        "--exposure-offset",
                        "-0.35",
                        "--no-spawn",
                        "--allow-version-mismatch"});
  Check(custom.options.host == "carla.local", "custom host");
  Check(custom.options.port == 2100, "custom port");
  Check(custom.options.traffic_manager_port == 8100,
        "custom Traffic Manager port");
  Check(custom.options.timeout_ms == 5000, "custom timeout");
  Check(custom.options.role_name == "ego", "custom role");
  Check(custom.options.blueprint_id == "vehicle.tesla.model3",
        "custom blueprint");
  Check(custom.options.spawn_point_index == 7, "custom spawn point");
  Check(custom.options.run_seconds == 15, "custom run duration");
  Check(custom.options.max_frames == 42, "custom frame limit");
  Check(custom.options.fixed_delta_seconds == 0.1, "custom fixed delta");
  Check(custom.options.gnss_sensor_tick_seconds == 0.2,
        "custom GNSS measurement period");
  Check(custom.options.gnss_max_age_seconds == 0.6,
        "custom GNSS freshness threshold");
  Check(custom.options.log_every_frames == 10, "custom log interval");
  Check(custom.options.viss_enabled, "VISS endpoint enabled");
  Check(custom.options.viss_bind_address == "0.0.0.0",
        "custom VISS bind address");
  Check(custom.options.viss_port == 7443, "custom VISS port");
  Check(custom.options.viss_certificate_chain_file == "server.pem",
        "custom VISS certificate");
  Check(custom.options.viss_private_key_file == "server-key.pem",
        "custom VISS private key");
  Check(custom.options.viss_strict_client_authentication,
        "strict VISS client authentication enabled");
  Check(custom.options.viss_client_trust_bundle_file == "client-ca.pem",
        "custom VISS client CA");
  Check(custom.options.viss_assignment_socket_file ==
            "/tmp/viss-assignment.sock",
        "custom VISS assignment socket");
  Check(custom.options.viss_initial_assignment_generation == 17,
        "custom restored assignment generation");
  Check(custom.options.viss_engineering_dashboard_certificate_sha256 ==
            std::string(64, 'a'),
        "custom Dashboard certificate fingerprint");
  Check(custom.options.viss_qualification_certificate_sha256 ==
            std::string(64, 'b'),
        "custom qualification certificate fingerprint");
  Check(custom.options.viss_max_clients == 4, "custom VISS client cap");
  Check(custom.options.viss_max_subscriptions_per_client == 6,
        "custom VISS subscription cap");
  Check(custom.options.viss_max_pending_messages_per_client == 3,
        "custom VISS outbound queue cap");
  Check(!custom.options.tick_owner, "observer mode");
  Check(!custom.options.spawn_if_missing, "spawning disabled");
  Check(!custom.options.require_matching_versions, "version mismatch allowed");
  Check(custom.options.real_time, "real-time pacing enabled");
  Check(custom.options.autopilot, "autopilot enabled");
  Check(custom.options.chase_camera, "chase camera enabled");
  Check(custom.options.chase_camera_response == 8.5,
        "custom chase camera response");
  Check(custom.options.chase_camera_update_hz == 90,
        "custom chase camera update rate");
  Check(custom.options.exposure_offset == -0.35, "custom exposure offset");

  Check(ParseCommandLine({"--help"}).command == Command::kHelp, "help command");
  Check(ParseCommandLine({"--version"}).command == Command::kVersion,
        "version command");
  Check(ParseCommandLine({"--run-seconds", "2"}).options.max_frames == 0,
        "wall-clock run overrides implicit one-frame limit");
  const auto development =
      ParseCommandLine({"--viss", "--viss-development", "--viss-cert",
                        "server.pem", "--viss-key", "server-key.pem"});
  Check(development.options.viss_development_profile &&
            !development.options.viss_strict_client_authentication,
        "server-auth-only VISS requires an explicit development profile");

  CheckThrows([] { ParseCommandLine({"--port", "0"}); }, "zero port rejected");
  CheckThrows([] { ParseCommandLine({"--port", "65536"}); },
              "oversized port rejected");
  CheckThrows([] { ParseCommandLine({"--traffic-manager-port", "0"}); },
              "zero Traffic Manager port rejected");
  CheckThrows([] { ParseCommandLine({"--traffic-manager-port", "65536"}); },
              "oversized Traffic Manager port rejected");
  CheckThrows([] { ParseCommandLine({"--timeout-ms"}); },
              "missing value rejected");
  CheckThrows([] { ParseCommandLine({"--host", "--no-spawn"}); },
              "option token rejected as a value");
  CheckThrows([] { ParseCommandLine({"--unknown"}); },
              "unknown option rejected");
  CheckThrows([] { ParseCommandLine({"--fixed-delta-seconds", "0"}); },
              "zero fixed delta rejected");
  CheckThrows([] { ParseCommandLine({"--fixed-delta-seconds", "1.1"}); },
              "oversized fixed delta rejected");
  CheckThrows([] { ParseCommandLine({"--log-every-frames", "0"}); },
              "zero log interval rejected");
  CheckThrows([] { ParseCommandLine({"--gnss-sensor-tick-seconds", "0"}); },
              "zero GNSS measurement period rejected");
  CheckThrows([] { ParseCommandLine({"--gnss-max-age-seconds", "61"}); },
              "oversized GNSS freshness threshold rejected");
  CheckThrows([] { ParseCommandLine({"--viss"}); },
              "VISS without TLS material rejected");
  CheckThrows([] { ParseCommandLine({"--viss-port", "0"}); },
              "zero VISS port rejected");
  CheckThrows([] { ParseCommandLine({"--viss-max-clients", "0"}); },
              "zero VISS client cap rejected");
  CheckThrows([] { ParseCommandLine({"--viss-development"}); },
              "development profile without VISS rejected");
  CheckThrows(
      [] {
        ParseCommandLine({"--viss", "--viss-cert", "server.pem", "--viss-key",
                          "server-key.pem", "--viss-development",
                          "--viss-bind-address", "0.0.0.0"});
      },
      "development VISS non-loopback bind rejected");
  CheckThrows(
      [] {
        ParseCommandLine({"--viss", "--viss-cert", "server.pem", "--viss-key",
                          "server-key.pem", "--viss-client-ca", "ca.pem"});
      },
      "strict material without explicit strict profile rejected");
  CheckThrows(
      [] {
        ParseCommandLine({"--viss", "--viss-cert", "server.pem", "--viss-key",
                          "server-key.pem", "--viss-strict-client-auth"});
      },
      "incomplete strict VISS configuration rejected");
  CheckThrows(
      [] {
        ParseCommandLine({"--viss", "--viss-cert", "server.pem", "--viss-key",
                          "server-key.pem", "--viss-strict-client-auth",
                          "--viss-client-ca", "ca.pem",
                          "--viss-assignment-socket", "/tmp/a.sock",
                          "--viss-assignment-generation", "0",
                          "--viss-dashboard-certificate-sha256",
                          std::string(64, 'A'), "--viss-max-clients", "4"});
      },
      "non-canonical strict certificate fingerprint rejected");
  CheckThrows([] { ParseCommandLine({"--chase-camera-response", "0"}); },
              "zero chase camera response rejected");
  CheckThrows([] { ParseCommandLine({"--chase-camera-update-hz", "10"}); },
              "low chase camera update rate rejected");
  CheckThrows([] { ParseCommandLine({"--exposure-offset", "-6"}); },
              "out-of-range exposure offset rejected");

  if (failures == 0) {
    std::cout << "runtime option tests passed\n";
  }
  return failures == 0 ? 0 : 1;
}
