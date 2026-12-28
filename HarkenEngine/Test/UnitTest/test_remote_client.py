from __future__ import annotations

import os
import struct
import sys
import unittest

sys.path.insert(
    0,
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "Tool", "HostControl"),
)

import remote_client  # noqa: E402
import harken_wire as wire  # noqa: E402

CURVE_HANDLES_OFFSET = 72  # inside VnCurveDesc


class PackStructTest(unittest.TestCase):
    def test_handle_array_packs_and_bounds(self) -> None:
        packed = remote_client.pack_struct(
            "VnCurveDesc",
            {"pointCount": 2,
             "points": [{"x": 0.0, "y": 0.0}, {"x": 1.0, "y": -6.0}],
             "handles": [
                 {"h1x": 0.0, "h1y": 0.0, "h2x": 1.0, "h2y": -6.0}
             ]})
        self.assertEqual(
            struct.unpack_from("<ffff", packed, CURVE_HANDLES_OFFSET),
            (0.0, 0.0, 1.0, -6.0),
        )
        with self.assertRaises(remote_client.WireProtocolError):
            remote_client.pack_struct(
                "VnCurveDesc",
                {"handles": [
                    {"h1x": 0.0, "h1y": 0.0, "h2x": 1.0, "h2y": 1.0}
                ] * 8},
            )


class OutputStructTest(unittest.TestCase):
    def test_fixed_arrays_are_bounded_by_the_reply(self) -> None:
        payload = bytes(88) + b"127.0.0.1" + bytes(512 - 9)
        status, end = remote_client.unpack_output("VnRemoteStatus", payload, 0)
        self.assertEqual(status["bindAddress"].rstrip(b"\x00"), b"127.0.0.1")
        self.assertEqual(end, len(payload))
        with self.assertRaises(remote_client.WireProtocolError):
            remote_client.unpack_output("VnRemoteStatus", payload[:-1], 0)

    def test_post_action_object_id_uses_wire_order_only(self) -> None:
        action = {"high": 17, "low": 23}
        desc = {"actionId": action, "emitter": 7, "callerSeed": 13}
        payload, _, _ = remote_client.encode_command("Vn_PostActionAtPosition", desc, -12000)
        self.assertEqual(payload[4:], struct.pack(">QQ", 17, 23) + struct.pack("<QQq", 7, 13, -12000))
        self.assertEqual(remote_client.pack_struct("VnObjectId", action), struct.pack("<QQ", 17, 23))
        with self.assertRaises(remote_client.WireProtocolError):
            remote_client.unpack_output("VnObjectId", payload[4:19], 0)

    def test_firing_id_and_signed_cursor(self) -> None:
        class Transport:
            def _write_frame(self, kind, payload):
                self.opcode = struct.unpack_from("<H", payload)[0]
                return 1

            def _await_reply(self, sequence):
                return wire.MSG["Reply"], struct.pack("<HHi", self.opcode, 0, 0) + self.data

        transport = Transport()
        transport.data = (struct.pack("<IIII", 72, 1, 0, 0) + struct.pack(">QQ", 17, 23)
                          + struct.pack("<QQQIIII", 2, 3, 4, 1, 0, 0, 1))
        _, rows = remote_client.RemoteClient.call(transport, "Vn_QueryActionFiring", 7)
        self.assertEqual(rows[0]["actionId"], {"high": 17, "low": 23})
        self.assertEqual(rows[0]["livePlayableCount"], 1)
        transport.data = struct.pack("<IIQQqQIIiI", 56, 0, 7, 4, -12000, 22000, 1, 48000, 0, 0)
        _, rows = remote_client.RemoteClient.call(transport, "Vn_ControlMusicActionV2", ({"firing": 7}, {}))
        self.assertEqual(rows[0]["positionFrame"], -12000)


class CaptureRowsTest(unittest.TestCase):
    def test_capture_targets_command_payload_is_capacity_only(self) -> None:
        payload, out_count, has_rows = remote_client.encode_command(
            "Vn_CapturePropertyTargets", 16)
        self.assertEqual(out_count, 1)  # requiredCount
        self.assertTrue(has_rows)
        expected = struct.pack(
            "<HH", wire.OPCODES["Vn_CapturePropertyTargets"], 0)
        expected += struct.pack("<I", 16)
        self.assertEqual(payload, expected)

    def test_row_section_of_partial_stride_raises(self) -> None:
        with self.assertRaises(remote_client.WireProtocolError):
            remote_client.unpack_rows("VnPropertyTargetInfo", b"\x00" * 47)


if __name__ == "__main__":
    unittest.main()
