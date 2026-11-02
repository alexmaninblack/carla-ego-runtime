#!/usr/bin/env python3
"""Run one interactive M6.2 live-handover drive with a VSS dashboard."""

from __future__ import annotations

import argparse
import fcntl
import importlib.util
import json
import os
import shlex
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import Any, Dict, Optional


def load_module(name: str, path: Path) -> Any:
    specification = importlib.util.spec_from_file_location(name, path)
    if specification is None or specification.loader is None:
        raise RuntimeError(f"cannot load {path}")
    module = importlib.util.module_from_spec(specification)
    sys.modules[name] = module
    specification.loader.exec_module(module)
    return module


TOOLS = Path(__file__).resolve().parent
M5 = load_module("m61_runner_m5", TOOLS / "run_m5.py")
CONTROLLER = load_module("m61_runner_config", TOOLS / "behavior_agent_controller.py")
STOP_REQUESTED = threading.Event()
PORTABLE_UNIX_SOCKET_PATH_MAX = 103


def request_stop(_signum: int, _frame: Any) -> None:
    STOP_REQUESTED.set()


def viss_trust_options(arguments: argparse.Namespace) -> tuple:
    """Keep the legacy profile explicit; strict mode never silently falls back."""
    names = ("viss_client_ca", "viss_assignment_socket", "viss_assignment_generation",
             "dashboard_certificate", "dashboard_private_key", "dashboard_certificate_sha256")
    values = [getattr(arguments, name, None) for name in names]
    if getattr(arguments, "viss_development", False):
        if any(value is not None for value in values):
            raise ValueError("mixed strict and development VISS configuration")
        return ["--viss-development"], []
    if any(value is None for value in values):
        raise ValueError("strict VISS requires client CA, assignment and Dashboard credentials")
    if type(arguments.viss_assignment_generation) is not int or not 0 <= arguments.viss_assignment_generation < 2**63:
        raise ValueError("invalid VISS assignment generation")
    import hashlib
    import ssl
    actual = hashlib.sha256(ssl.PEM_cert_to_DER_cert(arguments.dashboard_certificate.read_text())).hexdigest()
    if actual != arguments.dashboard_certificate_sha256:
        raise ValueError("Dashboard certificate does not match strict enrollment")
    return ["--viss-strict-client-auth", "--viss-client-ca", str(arguments.viss_client_ca),
        "--viss-assignment-socket", str(arguments.viss_assignment_socket),
        "--viss-assignment-generation", str(arguments.viss_assignment_generation),
        "--viss-dashboard-certificate-sha256", actual], ["--cert", str(arguments.dashboard_certificate),
        "--key", str(arguments.dashboard_private_key)]


def timeline_mark(path: Path, started_at: float, stage: str, **fields: Any) -> None:
    lock_path = path.with_suffix(path.suffix + ".lock")
    with lock_path.open("a", encoding="utf-8") as lock_file:
        fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX)
        try:
            try:
                payload = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError):
                payload = {"schema_version": 1, "stages": []}
            stages = payload.setdefault("stages", [])
            stages.append(
                {
                    "stage": stage,
                    "ts": M5.utc_now(),
                    "elapsed_seconds": time.time() - started_at,
                    **fields,
                }
            )
            M5.atomic_write_json(path, payload)
        finally:
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)


def wait_until_ready(process: Any, timeout: float, description: str) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if STOP_REQUESTED.is_set():
            raise InterruptedError("operator requested stop")
        if process.ready.wait(0.05):
            return
        if process.process.poll() is not None:
            raise RuntimeError(
                f"{process.name} exited with {process.process.returncode} "
                f"before {description}"
            )
    raise TimeoutError(f"timed out waiting for {description}")


def keyboard_command(
    arguments: argparse.Namespace, socket_file: Path, token_file: Path,
    telemetry_command: Optional[list[str]] = None,
    *, vision_source: Optional[str] = None,
) -> list[str]:
    bridge = [
        str(arguments.python),
        str(TOOLS / "keyboard_control_bridge.py"),
        "--socket",
        str(socket_file),
        "--token",
        str(token_file),
        "--client-id",
        "m6-keyboard-client",
    ]
    result = [
        str(arguments.keyboard_ui),
        shlex.join(bridge),
    ]
    if vision_source is not None:
        from uuid import UUID
        if str(UUID(vision_source)) != vision_source or not telemetry_command or getattr(arguments,'scene_command',None):
            raise ValueError('invalid native Vision composition')
        assignment=getattr(arguments,'viss_assignment_socket',None)
        connectivity=json.loads(getattr(arguments,'connectivity_command','null'))
        if not assignment or not Path(assignment).is_absolute() or not isinstance(connectivity,list) or not connectivity or not all(isinstance(v,str) and v for v in connectivity):
            raise ValueError('native Vision requires strict local assignment and connectivity')
        feed=[str(arguments.python),str(TOOLS/'native_vision_feed.py'),'--socket',str(assignment),'--source-id',vision_source,'--pull']
        return result+[json.dumps(telemetry_command),json.dumps(connectivity),'[]',json.dumps(feed),vision_source]
    if telemetry_command:
        result.append(json.dumps(telemetry_command))
        if getattr(arguments, "connectivity_command", None):
            command = json.loads(arguments.connectivity_command)
            if not isinstance(command, list) or not command or not all(isinstance(part, str) and part for part in command):
                raise ValueError("invalid connectivity command argv")
            result.append(json.dumps(command))
            if getattr(arguments, "scene_command", None):
                scene = json.loads(arguments.scene_command)
                if not isinstance(scene,list) or not scene or not all(isinstance(part,str) and part for part in scene):
                    raise ValueError("invalid scene command argv")
                result.append(json.dumps(scene))
    return result


def control_paths(control_directory: Path) -> tuple[Path, Path]:
    control_directory.mkdir(parents=True, exist_ok=True, mode=0o700)
    control_directory.chmod(0o700)
    socket_file = control_directory / "control.sock"
    if len(os.fsencode(socket_file)) > PORTABLE_UNIX_SOCKET_PATH_MAX:
        raise ValueError(
            "local control socket path exceeds the portable Unix-domain limit"
        )
    return socket_file, control_directory / "control.token"


def run(arguments: argparse.Namespace, config: Dict[str, Any]) -> bool:
    native_display=config.get('runtime',{}).get('vision_native_display',False)
    if type(native_display) is not bool:raise ValueError('invalid native Vision selection')
    vision_source=config['runtime'].get('vision_camera_source_id') if native_display else None
    if native_display and not vision_source:raise ValueError('native Vision Source required')
    run_directory = arguments.run_directory
    run_directory.mkdir(parents=True, exist_ok=True)
    effective_config = run_directory / "configuration.json"
    M5.atomic_write_json(effective_config, config)
    status_file = run_directory / "controller-status.json"
    gate_file = run_directory / "start.gate"
    socket_file, token_file = control_paths(arguments.control_directory)
    facts_socket_file = arguments.control_directory / "facts.sock"
    run_id = run_directory.name
    timeline_file = run_directory / "startup-timeline.json"
    manifest_path = run_directory / "manifest.json"
    if manifest_path.exists():
        raise RuntimeError(f"run directory is already in use: {run_directory}")
    log = M5.StructuredLog(run_directory / "events.jsonl")
    started_at = arguments.started_timestamp
    timeline_mark(timeline_file, started_at, "interactive_orchestrator_started")

    controller_command = [
        str(arguments.python),
        str(TOOLS / "external_control_controller.py"),
        "--config",
        str(effective_config),
        "--python-api-root",
        str(arguments.python_api_root),
        "--status-file",
        str(status_file),
        "--gate-file",
        str(gate_file),
        "--socket-file",
        str(socket_file),
        "--token-file",
        str(token_file),
        "--facts-socket-file", str(facts_socket_file),
        "--run-id", run_id,
        "--until-stopped",
    ]
    runtime_command = M5.runtime_command(
        arguments.runtime,
        config,
        arguments.certificate,
        arguments.private_key,
        True,
    )
    runtime_command.extend(["--control-facts-socket", str(facts_socket_file),
                            "--simulator-run-id", run_id])
    runtime_trust, dashboard_credentials = viss_trust_options(arguments)
    runtime_command.extend(runtime_trust)
    manifest: Dict[str, Any] = {
        "schema_version": 1,
        "run_id": run_directory.name,
        "status": "starting",
        "started_at": M5.utc_now(),
        "control_source": (
            "hybrid_brake_scenario_manual_handover"
            if config["controller"].get("scenario") is not None
            else "live_manual_autopilot_handover"
        ),
        "configuration": config,
        "session_lifetime": "until_stopped",
        "runtime_command": M5.public_runtime_options(runtime_command),
        "artifacts": {
            "events": "events.jsonl",
            "controller_status": "controller-status.json",
            "configuration": "configuration.json",
            "startup_timeline": "startup-timeline.json",
        },
    }
    M5.atomic_write_json(manifest_path, manifest)

    controller: Optional[Any] = None
    runtime: Optional[Any] = None
    keyboard: Optional[Any] = None
    keyboard_exit: Optional[int] = None
    dashboard_health: Dict[str, Any] = {}
    runtime_exit: Optional[int] = None
    controller_exit: Optional[int] = None
    success = False
    try:
        print("[1/6] Preparing the live-handover vehicle...", flush=True)
        controller = M5.CapturedProcess(
            "external_controller", controller_command, log
        )
        ready = M5.wait_for_status(
            status_file,
            {"ready", "failed"},
            controller,
            float(config["simulation"]["startup_gate_timeout_seconds"]),
        )
        if ready["state"] != "ready":
            raise RuntimeError(f"external controller did not become ready: {ready}")
        timeline_mark(
            timeline_file,
            started_at,
            "vehicle_ready",
            vehicle_id=ready.get("vehicle_id"),
        )

        print("[2/6] Starting VSS telemetry and chase camera...", flush=True)
        runtime = M5.CapturedProcess(
            "runtime", runtime_command, log, "VSS frame=", echo=False
        )
        wait_until_ready(
            runtime,
            float(config["simulation"]["startup_gate_timeout_seconds"]),
            "the first VSS frame",
        )
        timeline_mark(timeline_file, started_at, "first_vss_frame")
        gate_file.touch()

        print("[3/6] Verifying secure VISS telemetry...", flush=True)
        if not M5.run_viss_probe(
            arguments.viss_client, config, arguments.certificate, log, "start",
            client_credentials=dashboard_credentials
        ):
            raise RuntimeError("independent VISS start probe failed")
        timeline_mark(timeline_file, started_at, "viss_verified")

        print("[4/6] Preparing the native VSS telemetry feed...", flush=True)
        dashboard_command = M5.dashboard_command(arguments.viss_client, config, arguments.certificate)
        dashboard_command.extend(dashboard_credentials)
        dashboard_command[dashboard_command.index("--monitor")] = "--monitor-json"
        if arguments.demo_journal:
            dashboard_command.extend(["--demo-journal", str(arguments.demo_journal)])

        print("[5/6] Opening Driving Control and Telemetry...", flush=True)
        keyboard = M5.CapturedProcess(
            "keyboard",
            keyboard_command(arguments, socket_file, token_file, dashboard_command,vision_source=vision_source),
            log,
            "keyboard_ui_ready",
            echo=True,
        )
        wait_until_ready(keyboard, 10.0, "the keyboard-control window")
        timeline_mark(timeline_file, started_at, "keyboard_ready")
        if config["controller"].get("scenario") is not None:
            ready_message = (
                "[6/6] READY — start/restart the scripted scenario, choose "
                "Manual Control, Autopilot, or Safe Stop."
            )
        else:
            ready_message = (
                "[6/6] READY — choose Manual Control or Autopilot in the "
                "control window."
            )
        print(ready_message, flush=True)

        while keyboard.process.poll() is None:
            if STOP_REQUESTED.wait(0.1):
                keyboard.stop(allow_kill=False)
                break
            if controller.process.poll() is not None:
                raise RuntimeError("external controller stopped during live handover")
            if runtime.process.poll() is not None:
                raise RuntimeError("telemetry runtime stopped during live handover")
        keyboard_exit = int(keyboard.process.returncode)
        timeline_mark(
            timeline_file,
            started_at,
            "keyboard_session_finished",
            exit_code=keyboard_exit,
        )

        dashboard_health = {"presentation": "native", "owner": "keyboard_ui",
                            "sampleRecording": False}
        if not M5.run_viss_probe(
            arguments.viss_client, config, arguments.certificate, log, "end",
            client_credentials=dashboard_credentials
        ):
            raise RuntimeError("independent VISS end probe failed")
        runtime_exit = runtime.stop(allow_kill=False)
        runtime = None
        controller_exit = controller.stop(allow_kill=False)
        controller = None
        final_status = M5.read_json(status_file)
        success = (
            keyboard_exit == 0
            and runtime_exit == 0
            and controller_exit == 0
            and final_status is not None
            and final_status.get("state") == "stopped"
        )
        manifest.update(
            {
                "status": "completed" if success else "failed",
                "finished_at": M5.utc_now(),
                "keyboard_exit_code": keyboard_exit,
                "runtime_exit_code": runtime_exit,
                "controller_exit_code": controller_exit,
                "controller_final": final_status,
                "dashboard_health": dashboard_health,
            }
        )
        M5.atomic_write_json(manifest_path, manifest)
        timeline_mark(timeline_file, started_at, "interactive_cleanup_complete")
        timeline_file.with_suffix(timeline_file.suffix + ".lock").unlink(
            missing_ok=True
        )
        print("Live-handover session stopped cleanly.", flush=True)
        return success
    except (
        OSError,
        RuntimeError,
        TimeoutError,
        subprocess.TimeoutExpired,
        InterruptedError,
    ) as error:
        manifest.update(
            {
                "status": "failed",
                "finished_at": M5.utc_now(),
                "error": str(error),
            }
        )
        M5.atomic_write_json(manifest_path, manifest)
        timeline_mark(timeline_file, started_at, "interactive_failed", error=str(error))
        print(f"M6.2 interactive error: {error}", file=sys.stderr, flush=True)
        return False
    finally:
        if keyboard is not None and keyboard.process.poll() is None:
            keyboard.stop(allow_kill=False)
        if runtime is not None and runtime.process.poll() is None:
            runtime.stop(allow_kill=False)
        if controller is not None and controller.process.poll() is None:
            controller.stop(allow_kill=False)
        log.close()
        print(f"M6.2 artifacts: {run_directory}", flush=True)


def parse_arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", required=True, type=Path)
    parser.add_argument("--runtime", required=True, type=Path)
    parser.add_argument("--viss-client", required=True, type=Path)
    parser.add_argument("--python", type=Path, default=Path(sys.executable))
    parser.add_argument("--python-api-root", required=True, type=Path)
    parser.add_argument("--certificate", required=True, type=Path)
    parser.add_argument("--private-key", required=True, type=Path)
    parser.add_argument("--keyboard-ui", required=True, type=Path)
    parser.add_argument("--run-directory", required=True, type=Path)
    parser.add_argument("--control-directory", required=True, type=Path)
    parser.add_argument("--demo-journal", type=Path, help="read-only existing Demo Control journal for audience context")
    parser.add_argument("--connectivity-command", help="trusted Demo Control argv prefix for the selected-vehicle external link")
    parser.add_argument("--scene-command",help="trusted Demo Control simulation argv prefix for Test road recovery and maneuvers")
    parser.add_argument("--started-timestamp", required=True, type=float)
    parser.add_argument("--viss-development", action="store_true",
                        help="explicit local server-TLS profile; no client mTLS")
    parser.add_argument("--viss-client-ca", type=Path)
    parser.add_argument("--viss-assignment-socket", type=Path)
    parser.add_argument("--viss-assignment-generation", type=int)
    parser.add_argument("--dashboard-certificate", type=Path)
    parser.add_argument("--dashboard-private-key", type=Path)
    parser.add_argument("--dashboard-certificate-sha256")
    return parser.parse_args()


def main() -> int:
    signal.signal(signal.SIGINT, request_stop)
    signal.signal(signal.SIGTERM, request_stop)
    arguments = parse_arguments()
    try:
        viss_trust_options(arguments)
        config = CONTROLLER.load_config(arguments.config)
        if config["controller"]["type"] != "external_control":
            raise ValueError("M6.2 requires controller.type=external_control")
        for path in (
            arguments.config,
            arguments.runtime,
            arguments.viss_client,
            arguments.python,
            arguments.python_api_root,
            arguments.certificate,
            arguments.private_key,
            arguments.keyboard_ui,
        ):
            if not path.exists():
                raise ValueError(f"required path does not exist: {path}")
        return 0 if run(arguments, config) else 2
    except (OSError, ValueError) as error:
        print(f"M6.2 configuration error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
