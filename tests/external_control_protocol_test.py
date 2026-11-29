import socket
import json
import os
import sys
import tempfile
import time
import unittest
from unittest import mock
from pathlib import Path

REPOSITORY = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPOSITORY))

from tools.external_control_protocol import (
    ControllerFactsStreamSender,
    ControllerFactsState,
    ControlProtocolError,
    ExternalControlState,
    LocalControlServer,
    encode_controller_gateway_record,
    frame_controller_gateway_record,
    request,
)


def acquire(state, now=1.0):
    return state.handle(
        {
            "version": 1,
            "action": "acquire",
            "requestId": "a1",
            "clientId": "test-driver",
            "token": "secret",
        },
        now,
    )["sessionId"]


def command(state, session, sequence, now, **values):
    payload = {
        "version": 1,
        "action": "command",
        "requestId": f"c{sequence}",
        "sessionId": session,
        "sequence": sequence,
        "throttle": 0.0,
        "brake": 0.0,
        "steering": 0.0,
    }
    payload.update(values)
    return state.handle(payload, now)


def acquire_v2(state, now=1.0):
    return state.handle(
        {
            "version": 2,
            "action": "acquire",
            "requestId": "a2",
            "clientId": "handover-test-driver",
            "token": "secret",
        },
        now,
    )["sessionId"]


def set_mode(state, session, mode, now):
    return state.handle(
        {
            "version": 2,
            "action": "set_mode",
            "requestId": f"mode-{mode}",
            "sessionId": session,
            "mode": mode,
        },
        now,
    )


def acquire_v3(state, now=1.0):
    return state.handle(
        {
            "version": 3,
            "action": "acquire",
            "requestId": "a3",
            "clientId": "scenario-test-driver",
            "token": "secret",
        },
        now,
    )


class ExternalControlStateTests(unittest.TestCase):
    def setUp(self):
        self.events = []
        self.state = ExternalControlState(
            "secret",
            command_timeout_seconds=0.25,
            ownership_timeout_seconds=1.0,
            event_sink=lambda event, fields: self.events.append((event, fields)),
        )

    def test_safe_stop_before_acquisition(self):
        control = self.state.current_control(0.0)
        self.assertTrue(control.safe_stop)
        self.assertEqual(control.brake, 1.0)
        self.assertEqual(control.reason, "startup")

    def test_authentication_and_exclusive_ownership(self):
        with self.assertRaisesRegex(ControlProtocolError, "unavailable") as failure:
            self.state.handle(
                {
                    "version": 1,
                    "action": "acquire",
                    "requestId": "bad",
                    "clientId": "test",
                    "token": "wrong",
                },
                0.0,
            )
        self.assertEqual(failure.exception.code, "unauthorized")
        acquire(self.state)
        with self.assertRaises(ControlProtocolError) as busy:
            acquire(self.state, 2.0)
        self.assertEqual(busy.exception.code, "control_busy")

    def test_command_is_applied_and_sequence_strictly_increases(self):
        session = acquire(self.state)
        command(self.state, session, 1, 1.1, throttle=0.5, steering=-0.25)
        control = self.state.current_control(1.2)
        self.assertFalse(control.safe_stop)
        self.assertEqual(control.throttle, 0.5)
        self.assertEqual(control.steering, -0.25)
        with self.assertRaises(ControlProtocolError) as replay:
            command(self.state, session, 1, 1.2)
        self.assertEqual(replay.exception.code, "invalid_sequence")

    def test_out_of_range_and_simultaneous_pedals_are_rejected(self):
        session = acquire(self.state)
        with self.assertRaises(ControlProtocolError) as range_error:
            command(self.state, session, 1, 1.1, steering=1.5)
        self.assertEqual(range_error.exception.code, "invalid_command")
        with self.assertRaises(ControlProtocolError):
            command(self.state, session, 2, 1.2, throttle=0.2, brake=0.1)

    def test_manual_gear_is_opt_in_and_cleared_on_command_timeout(self):
        session = acquire(self.state)
        with self.assertRaises(ControlProtocolError):
            command(self.state, session, 1, 1.1, gear="R")

        state = ExternalControlState("secret", 0.25, 1, manual_gear_supported=True)
        session = acquire(state)
        with self.assertRaises(ControlProtocolError):
            command(state, session, 1, 1.1, gear="R")
        for invalid in (None, "X", True):
            with self.assertRaises(ControlProtocolError):
                command(state, session, 1, 1.1, version=3, gear=invalid)
        for sequence, gear in enumerate(("P", "R", "N", "D"), 1):
            command(state, session, sequence, 1.1, version=3, gear=gear)
            self.assertEqual(state.current_control(1.2).gear, gear)
        self.assertIsNone(state.current_control(1.4).gear)
        self.assertTrue(state.current_control(1.4).safe_stop)

    def test_heartbeat_does_not_keep_an_old_command_active(self):
        session = acquire(self.state)
        command(self.state, session, 1, 1.1, throttle=0.4)
        driving_generation = self.state.current_control(1.2).mode_generation
        self.state.handle(
            {
                "version": 1,
                "action": "heartbeat",
                "requestId": "h1",
                "sessionId": session,
            },
            1.3,
        )
        control = self.state.current_control(1.36)
        self.assertTrue(control.safe_stop)
        self.assertEqual(control.mode, "safe_stop")
        self.assertGreater(control.mode_generation, driving_generation)
        self.assertEqual(control.reason, "command_timeout")
        self.assertTrue(self.state.snapshot()["session_active"])
        command(self.state, session, 2, 1.37, throttle=0.2)
        recovered = self.state.current_control(1.38)
        self.assertEqual(recovered.mode, "manual")
        self.assertGreater(recovered.mode_generation, control.mode_generation)

    def test_ownership_timeout_drops_session(self):
        session = acquire(self.state)
        command(self.state, session, 1, 1.1, throttle=0.4)
        control = self.state.current_control(2.2)
        self.assertTrue(control.safe_stop)
        self.assertEqual(control.reason, "ownership_timeout")
        self.assertFalse(self.state.snapshot()["session_active"])

    def test_release_and_disconnect_select_safe_stop(self):
        session = acquire(self.state)
        command(self.state, session, 1, 1.1, throttle=0.3)
        self.state.handle(
            {
                "version": 1,
                "action": "release",
                "requestId": "r1",
                "sessionId": session,
            },
            1.2,
        )
        self.assertEqual(self.state.current_control(1.2).reason, "release")
        new_session = acquire(self.state, 2.0)
        command(self.state, new_session, 1, 2.1, throttle=0.2)
        self.state.disconnect(new_session)
        self.assertEqual(self.state.current_control(2.2).reason, "disconnect")

    def test_v2_starts_safe_and_switches_manual_autopilot_manual(self):
        session = acquire_v2(self.state)
        self.assertEqual(self.state.current_control(1.0).mode, "safe_stop")
        set_mode(self.state, session, "manual", 1.1)
        command(self.state, session, 1, 1.2, throttle=0.3)
        manual = self.state.current_control(1.2)
        self.assertEqual(manual.mode, "manual")
        self.assertEqual(manual.throttle, 0.3)
        set_mode(self.state, session, "autopilot", 1.3)
        automatic = self.state.current_control(1.5)
        self.assertEqual(automatic.mode, "autopilot")
        self.assertFalse(automatic.safe_stop)
        set_mode(self.state, session, "manual", 1.6)
        resumed = self.state.current_control(1.6)
        self.assertEqual(resumed.mode, "safe_stop")
        self.assertTrue(resumed.safe_stop)
        command(self.state, session, 2, 1.7, throttle=0.2)
        self.assertEqual(self.state.current_control(1.7).mode, "manual")

    def test_commands_are_rejected_outside_manual_mode(self):
        session = acquire_v2(self.state)
        with self.assertRaises(ControlProtocolError) as stopped:
            command(self.state, session, 1, 1.1, throttle=0.2)
        self.assertEqual(stopped.exception.code, "invalid_mode")
        set_mode(self.state, session, "autopilot", 1.2)
        with self.assertRaises(ControlProtocolError) as automatic:
            command(self.state, session, 1, 1.3, throttle=0.2)
        self.assertEqual(automatic.exception.code, "invalid_mode")

    def test_manual_first_command_has_full_budget_without_releasing_brake(self):
        session = acquire_v3(self.state)["sessionId"]
        set_mode(self.state, session, "manual", 1.1)
        for instant in (1.116, 1.2, 1.349):
            applied = self.state.current_control(instant)
            self.assertEqual(applied.reason, "awaiting_command")
            self.assertEqual((applied.throttle, applied.brake), (0, 1))
            self.assertTrue(applied.safe_stop)
        self.assertEqual(self.state.snapshot()["command_timeouts"], 0)
        command(self.state, session, 1, 1.349, throttle=.2)
        self.assertEqual(self.state.current_control(1.35).mode, "manual")

    def test_missing_first_command_still_times_out_and_heartbeat_does_not_extend_it(self):
        session = acquire_v3(self.state)["sessionId"]
        set_mode(self.state, session, "manual", 1.1)
        self.state.handle(dict(version=3, action="heartbeat", requestId="h",
                               sessionId=session), 1.34)
        applied = self.state.current_control(1.351)
        self.assertEqual(applied.reason, "command_timeout")
        self.assertEqual((applied.throttle, applied.brake), (0, 1))
        self.assertEqual(self.state.snapshot()["command_timeouts"], 1)

        set_mode(self.state, session, "manual", 1.4)
        self.assertEqual(self.state.current_control(1.416).reason, "awaiting_command")
        command(self.state, session, 1, 1.45, throttle=.2)
        self.assertEqual(self.state.current_control(1.46).mode, "manual")

    def test_mode_selection_is_idempotent_and_sequence_never_rewinds(self):
        session = acquire_v2(self.state)
        set_mode(self.state, session, "manual", 1.1)
        command(self.state, session, 4, 1.2, throttle=0.2)
        set_mode(self.state, session, "manual", 1.3)
        still_driving = self.state.current_control(1.3)
        self.assertEqual(still_driving.throttle, 0.2)
        self.assertFalse(still_driving.safe_stop)
        set_mode(self.state, session, "autopilot", 1.4)
        set_mode(self.state, session, "manual", 1.5)
        with self.assertRaises(ControlProtocolError) as replay:
            command(self.state, session, 4, 1.6, throttle=0.5)
        self.assertEqual(replay.exception.code, "invalid_sequence")
        command(self.state, session, 5, 1.6, throttle=0.3)

    def test_mode_validator_can_reject_autopilot(self):
        state = ExternalControlState(
            "secret",
            0.25,
            1.0,
            mode_validator=lambda mode: "return to road" if mode == "autopilot" else None,
        )
        session = acquire_v2(state)
        with self.assertRaises(ControlProtocolError) as unavailable:
            set_mode(state, session, "autopilot", 1.1)
        self.assertEqual(unavailable.exception.code, "mode_unavailable")
        self.assertEqual(state.snapshot()["mode"], "safe_stop")

    def test_disconnect_from_autopilot_always_selects_safe_stop(self):
        session = acquire_v2(self.state)
        set_mode(self.state, session, "autopilot", 1.1)
        self.state.disconnect(session)
        stopped = self.state.current_control(1.2)
        self.assertEqual(stopped.mode, "safe_stop")
        self.assertTrue(stopped.safe_stop)
        self.assertEqual(stopped.brake, 1.0)

    def test_v3_scenario_reselection_increments_generation(self):
        state = ExternalControlState(
            "secret",
            0.25,
            1.0,
            available_modes={"safe_stop", "manual", "scenario"},
        )
        acquired = acquire_v3(state)
        self.assertEqual(
            acquired["availableModes"], ["manual", "safe_stop", "scenario"]
        )
        session = acquired["sessionId"]
        first = set_mode(state, session, "scenario", 1.1)
        second = set_mode(state, session, "scenario", 1.2)
        self.assertGreater(second["modeGeneration"], first["modeGeneration"])
        self.assertEqual(state.snapshot()["scenario_activations"], 2)

    def test_controller_can_report_scenario_completion_as_safe_stop(self):
        state = ExternalControlState(
            "secret",
            0.25,
            1.0,
            available_modes={"safe_stop", "manual", "scenario"},
        )
        acquired = acquire_v3(state)
        session = acquired["sessionId"]
        set_mode(state, session, "scenario", 1.1)
        state.force_safe_stop("scenario_complete")
        stopped = state.current_control(1.2)
        self.assertEqual(stopped.mode, "safe_stop")
        self.assertEqual(stopped.reason, "scenario_complete")
        heartbeat = state.handle(
            {
                "version": 3,
                "action": "heartbeat",
                "requestId": "h3",
                "sessionId": session,
            },
            1.2,
        )
        self.assertEqual(heartbeat["mode"], "safe_stop")
        self.assertEqual(heartbeat["reason"], "scenario_complete")

    def test_unconfigured_scenario_mode_is_rejected(self):
        state = ExternalControlState(
            "secret",
            0.25,
            1.0,
            available_modes={"safe_stop", "manual"},
        )
        session = acquire_v3(state)["sessionId"]
        with self.assertRaises(ControlProtocolError) as unavailable:
            set_mode(state, session, "scenario", 1.1)
        self.assertEqual(unavailable.exception.code, "mode_unavailable")

    def test_default_modes_do_not_advertise_optional_scenario(self):
        state = ExternalControlState("secret", 0.25, 1.0)
        acquired = acquire_v3(state)
        self.assertEqual(
            acquired["availableModes"], ["autopilot", "manual", "safe_stop"]
        )


class ControllerGatewayHandoffTests(unittest.TestCase):
    def test_closed_record_and_one_frame_reset_discontinuity(self):
        state = ControllerFactsState()
        self.assertTrue(state.begin_transition("scenario", 1, True))
        self.assertEqual(state.active_mode, "safe_stop")
        self.assertEqual(state.transition_state, "preparing")
        state.complete_transition("scenario", reset_completed=True)
        first = json.loads(
            state.completed_frame(
                run_id="run-a",
                ego_actor_id=42,
                frame_id=10,
                simulation_time=0.5,
            )
        )
        second = json.loads(
            state.completed_frame(
                run_id="run-a",
                ego_actor_id=42,
                frame_id=11,
                simulation_time=0.55,
            )
        )
        self.assertEqual(first["activeMode"], "SCENARIO")
        self.assertEqual(first["transitionState"], "STABLE")
        self.assertEqual(first["controlGeneration"], 1)
        self.assertEqual(first["resetGeneration"], 1)
        self.assertTrue(first["resetDiscontinuity"])
        self.assertFalse(second["resetDiscontinuity"])

    def test_idempotent_mode_does_not_advance_generation(self):
        state = ControllerFactsState()
        self.assertFalse(state.begin_transition("safe_stop", 0, False))
        record = json.loads(
            state.completed_frame(
                run_id="run-a",
                ego_actor_id=42,
                frame_id=1,
                simulation_time=0.05,
            )
        )
        self.assertEqual(record["controlGeneration"], 0)

    def test_failed_transition_reports_safe_stop_on_one_real_frame(self):
        state = ControllerFactsState()
        state.begin_transition("manual", 1, False)
        state.fail_transition()
        failed = json.loads(
            state.completed_frame(
                run_id="run-a",
                ego_actor_id=42,
                frame_id=2,
                simulation_time=0.1,
            )
        )
        stable = json.loads(
            state.completed_frame(
                run_id="run-a",
                ego_actor_id=42,
                frame_id=3,
                simulation_time=0.15,
            )
        )
        self.assertEqual(failed["activeMode"], "SAFE_STOP")
        self.assertEqual(failed["transitionState"], "FAILED")
        self.assertEqual(stable["transitionState"], "STABLE")

    def test_generation_regression_and_reset_mismatch_are_rejected(self):
        state = ControllerFactsState()
        state.begin_transition("manual", 2, False)
        with self.assertRaisesRegex(ValueError, "reset completion"):
            state.complete_transition("manual", reset_completed=True)
        state.complete_transition("manual", reset_completed=False)
        with self.assertRaisesRegex(ValueError, "must increase"):
            state.begin_transition("autopilot", 1, False)

    def test_selector_is_attached_to_each_completed_manual_frame(self):
        state = ControllerFactsState()
        state.begin_transition("manual", 1, False)
        state.complete_transition("manual", reset_completed=False)

        def completed(frame, gear):
            return json.loads(state.completed_frame(
                run_id="run-a", ego_actor_id=42, frame_id=frame,
                simulation_time=frame / 10, selected_gear=gear,
            ))

        for frame, gear in enumerate(("P", "D", "N", "R", "N"), 1):
            record = completed(frame, gear)
            self.assertEqual((record["frameId"], record["selectedGear"]), (frame, gear))

        with self.assertRaises(ValueError):
            completed(6, "X")
        state.begin_transition("safe_stop", 2, False)
        state.complete_transition("safe_stop", reset_completed=False)
        self.assertNotIn("selectedGear", completed(7, None))
        self.assertEqual(completed(8, "P")["selectedGear"], "P")
        with self.assertRaisesRegex(ValueError, "Safe Stop Park"):
            completed(9, "N")
        state.begin_transition("autopilot", 3, False)
        state.complete_transition("autopilot", reset_completed=False)
        with self.assertRaisesRegex(ValueError, "Safe Stop Park"):
            completed(10, "P")

    def test_record_codec_rejects_invalid_values(self):
        values = {
            "run_id": "run-a",
            "ego_actor_id": 42,
            "frame_id": 1,
            "simulation_time": 0.05,
            "active_mode": "safe_stop",
            "transition_state": "stable",
            "control_generation": 0,
            "reset_generation": 0,
            "reset_in_progress": False,
            "reset_discontinuity": False,
        }
        payload = encode_controller_gateway_record(**values)
        self.assertLessEqual(len(payload), 4096)
        self.assertEqual(set(json.loads(payload)), {
            "schemaVersion", "runId", "egoActorId", "frameId",
            "simulationTime", "activeMode", "transitionState",
            "controlGeneration", "resetGeneration", "resetInProgress",
            "resetDiscontinuity",
        })
        for name, value in {
            "run_id": "",
            "ego_actor_id": True,
            "frame_id": -1,
            "simulation_time": float("nan"),
            "active_mode": "requested",
            "transition_state": "unknown",
        }.items():
            invalid = dict(values)
            invalid[name] = value
            with self.assertRaises(ValueError, msg=name):
                encode_controller_gateway_record(**invalid)

    def test_nonblocking_stream_sender_uses_uint32_be_framing(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "facts.sock"
            receiver = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            receiver.bind(str(path))
            receiver.listen(1)
            sender = ControllerFactsStreamSender(path)
            payload = encode_controller_gateway_record(
                run_id="run-a",
                ego_actor_id=42,
                frame_id=1,
                simulation_time=0.05,
                active_mode="safe_stop",
                transition_state="stable",
                control_generation=0,
                reset_generation=0,
                reset_in_progress=False,
                reset_discontinuity=False,
            )
            connection = None
            try:
                self.assertTrue(sender.send(payload))
                connection, _ = receiver.accept()
                framed = b""
                while len(framed) < len(payload) + 4:
                    framed += connection.recv(len(payload) + 4 - len(framed))
                self.assertEqual(framed[:4], len(payload).to_bytes(4, "big"))
                self.assertEqual(framed[4:], payload)
                self.assertEqual(sender.sent, 1)
                self.assertEqual(sender.dropped, 0)
            finally:
                sender.close()
                if connection is not None:
                    connection.close()
                receiver.close()

    def test_missing_receiver_is_loss_and_never_reconnects(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "missing.sock"
            sender = ControllerFactsStreamSender(path)
            receiver = None
            try:
                self.assertFalse(sender.send(b"{}"))
                self.assertEqual(sender.dropped, 1)
                receiver = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                receiver.bind(str(path))
                receiver.listen(1)
                receiver.settimeout(0.05)
                self.assertFalse(sender.send(b"{}"))
                self.assertEqual(sender.dropped, 2)
                with self.assertRaises(socket.timeout):
                    receiver.accept()
            finally:
                sender.close()
                if receiver is not None:
                    receiver.close()

    def test_wrong_peer_uid_fails_before_a_record_is_sent(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "facts.sock"
            receiver = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            receiver.bind(str(path))
            receiver.listen(1)
            sender = ControllerFactsStreamSender(path)
            connection = None
            try:
                with mock.patch(
                    "tools.external_control_protocol._peer_effective_uid",
                    return_value=os.geteuid() + 1,
                ):
                    self.assertFalse(sender.send(b"{}"))
                connection, _ = receiver.accept()
                self.assertEqual(connection.recv(1), b"")
                self.assertEqual(sender.sent, 0)
                self.assertEqual(sender.dropped, 1)
            finally:
                sender.close()
                if connection is not None:
                    connection.close()
                receiver.close()

    def test_partial_write_or_backpressure_permanently_closes_channel(self):
        for result in (1, BlockingIOError()):
            fake_socket = mock.Mock()
            if isinstance(result, BaseException):
                fake_socket.send.side_effect = result
            else:
                fake_socket.send.return_value = result
            with mock.patch(
                "tools.external_control_protocol.socket.socket",
                return_value=fake_socket,
            ), mock.patch(
                "tools.external_control_protocol._peer_effective_uid",
                return_value=os.geteuid(),
            ):
                sender = ControllerFactsStreamSender(Path("/tmp/facts.sock"))
                self.assertFalse(sender.send(b"{}"))
                self.assertFalse(sender.send(b"{}"))
                self.assertEqual(fake_socket.connect.call_count, 1)
                self.assertEqual(fake_socket.send.call_count, 1)
                self.assertEqual(sender.sent, 0)
                self.assertEqual(sender.dropped, 2)

    def test_frame_rejects_zero_or_oversize_body(self):
        with self.assertRaises(ValueError):
            frame_controller_gateway_record(b"")
        with self.assertRaises(ValueError):
            frame_controller_gateway_record(b"x" * 4097)


class LocalControlServerTests(unittest.TestCase):
    def test_socket_and_token_are_private_and_cleanup_is_complete(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            socket_path = root / "control.sock"
            token_path = root / "control.token"
            token = LocalControlServer.create_token_file(token_path)
            state = ExternalControlState(token, 0.25, 1.0)
            server = LocalControlServer(socket_path, token_path, state)
            server.start()
            self.assertEqual(token_path.stat().st_mode & 0o777, 0o600)
            self.assertEqual(socket_path.stat().st_mode & 0o777, 0o600)
            connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            connection.connect(str(socket_path))
            response = request(
                connection,
                {
                    "version": 1,
                    "action": "acquire",
                    "requestId": "a1",
                    "clientId": "integration-test",
                    "token": token,
                },
            )
            self.assertEqual(response["status"], "ok")
            self.assertTrue(response["ts"].endswith("Z"))
            connection.close()
            deadline = time.monotonic() + 1
            while state.snapshot()["session_active"] and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertFalse(state.snapshot()["session_active"])
            server.stop()
            self.assertFalse(socket_path.exists())
            self.assertFalse(token_path.exists())

    def test_second_connection_observes_busy_ownership(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            socket_path = root / "control.sock"
            token_path = root / "control.token"
            token = LocalControlServer.create_token_file(token_path)
            state = ExternalControlState(token, 0.25, 1.0)
            server = LocalControlServer(socket_path, token_path, state)
            server.start()
            first = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            second = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            first.connect(str(socket_path))
            second.connect(str(socket_path))
            acquired = request(
                first,
                {
                    "version": 1,
                    "action": "acquire",
                    "requestId": "first",
                    "clientId": "first",
                    "token": token,
                },
            )
            self.assertEqual(acquired["status"], "ok")
            busy = request(
                second,
                {
                    "version": 1,
                    "action": "acquire",
                    "requestId": "second",
                    "clientId": "second",
                    "token": token,
                },
            )
            self.assertEqual(busy["error"]["code"], "control_busy")
            first.close()
            second.close()
            server.stop()


if __name__ == "__main__":
    unittest.main()
