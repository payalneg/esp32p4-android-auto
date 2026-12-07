"""Decoder tests using frames captured from real JK-BMS units.

Sources: syssi/esphome-jk-bms, components/jk_bms_ble/jk_bms_ble.cpp (MIT).
Run with:  python -m unittest -v
"""

import unittest

import jkbms

# JK-B2A24S15P, 16 cells, 24S layout, SOC 84 %, 68.494/81.000 Ah, 53.251 V.
CELL_INFO_24S = bytes.fromhex(
    "55AAEB90028CFF0C010D010DFF0C010D010DFF0C010D010D010D010DFF0C"
    "010D010D010D010D00000000000000000000000000000000FFFF0000000D"
    "000000009D0196018C018701840184018301840185018101830186018201"
    "8201830185010000000000000000000000000000000000000000000003D0"
    "00000000000000000000BE00BF00D2000000000000548E0B0100683C0100"
    "000000003D04000064007904CA0310000101AA0600000000000000000000"
    "0000070001000000D50200000000AED63B400000000058AAFDFF00000001"
    "00020000ECE64F0000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000CD"
)

DEVICE_INFO = bytes.fromhex(
    "55AAEB90039F4A4B2D4232413234533135500000000031302E5857000000"
    "31302E303700000040AF0100060000004A4B2D4232413234533135500000"
    "000031323334000000000000000000000000323230343037000032303231"
    "363032303936003030303000496E70757420557365726461746100003132"
    "333435360000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000065"
)

# JK-BD6A24S6PD (V20, firmware 20.28), 16S Li-ion pack in a 32-cell frame.
# Captured from the target pack: SOC 45 %, 14.341/32.000 Ah, 58.234 V,
# +1.741 A.  Cells 17..32 are empty; the old detector picked 24S here.
CELL_INFO_32S_16S = bytes.fromhex(
    "55AAEB9002A6390E370E370E370E370E370E370E370E370E370E370E390E390E39"
    "0E390E390E00000000000000000000000000000000000000000000000000000000"
    "00000000FFFF0000380E02000001980198019101880181017601700167016A0170"
    "01780182018D019801A301A1010000000000000000000000000000000000000000"
    "000000000000000000000000EC00000000007AE30000098C0100CD06000030F8B8"
    "00000000000000002D05380000007D000000000000CB64000064000000DDE50100"
    "01010000000000000000000000000000FF000100000001003A000000E3D91E4000"
    "000000BF160000000001010B0001003BBC0D0000000000EC0030F830F8C727DDCF"
    "E60C5E0000008051010000010101000000000000000000FEDF7FDC0F0100800B00"
    "000004"
)



class CharacteristicPickTests(unittest.TestCase):
    """0xFFE1 must be selected by UUID, not as "first writable"."""

    class Ch:
        def __init__(self, uuid, props, handle):
            self.uuid = uuid
            self.properties = props
            self.handle = handle

    def old_module(self):
        # C8:47:8C:… 0xFFE2 write-only at 0x10, then 0xFFE1 at 0x12.
        return [
            self.Ch(jkbms.JK_CHAR_UUID.replace("ffe1", "ffe2"),
                    ["write-without-response"], 0x10),
            self.Ch(jkbms.JK_CHAR_UUID,
                    ["notify", "write", "write-without-response"], 0x12),
        ]

    def new_module(self):
        # 20:21:11:… write-only 0xFFE1 at 0x03, notify 0xFFE1 at 0x05.
        return [
            self.Ch(jkbms.JK_CHAR_UUID,
                    ["write", "write-without-response"], 0x03),
            self.Ch(jkbms.JK_CHAR_UUID, ["read", "notify"], 0x05),
        ]

    def test_old_module_skips_ffe2(self):
        notify, write = jkbms.pick_characteristics(self.old_module())
        self.assertEqual(notify.handle, 0x12)
        self.assertEqual(write.handle, 0x12)
        self.assertEqual(jkbms.uuid16(write.uuid), 0xFFE1)

    def test_new_module_uses_separate_write_char(self):
        notify, write = jkbms.pick_characteristics(self.new_module())
        self.assertEqual(notify.handle, 0x05)
        self.assertEqual(write.handle, 0x03)
        self.assertEqual(jkbms.uuid16(write.uuid), 0xFFE1)

    def test_falls_back_when_service_has_no_ffe1(self):
        chs = [
            self.Ch("0000fff3-0000-1000-8000-00805f9b34fb",
                    ["write-without-response"], 0x20),
            self.Ch("0000fff4-0000-1000-8000-00805f9b34fb",
                    ["notify"], 0x22),
        ]
        notify, write = jkbms.pick_characteristics(chs)
        self.assertEqual(notify.handle, 0x22)
        self.assertEqual(write.handle, 0x20)

    def test_notify_on_another_uuid_is_still_used(self):
        # Hypothetical third variant: requests on 0xFFE1, notifications on
        # 0xFFE2. Filtering strictly by 0xFFE1 would leave no notify channel.
        chs = [
            self.Ch(jkbms.JK_CHAR_UUID, ["write", "write-without-response"], 0x03),
            self.Ch(jkbms.JK_CHAR_UUID.replace("ffe1", "ffe2"), ["notify"], 0x05),
        ]
        notify, write = jkbms.pick_characteristics(chs)
        self.assertEqual(notify.handle, 0x05)
        self.assertEqual(jkbms.uuid16(notify.uuid), 0xFFE2)
        self.assertEqual(write.handle, 0x03)
        self.assertEqual(jkbms.uuid16(write.uuid), 0xFFE1)

    def test_missing_notify_raises(self):
        chs = [self.Ch(jkbms.JK_CHAR_UUID, ["write"], 0x03)]
        with self.assertRaises(RuntimeError):
            jkbms.pick_characteristics(chs)

    def test_uuid16(self):
        self.assertEqual(jkbms.uuid16(jkbms.JK_CHAR_UUID), 0xFFE1)
        self.assertEqual(jkbms.uuid16("ffe1"), 0xFFE1)
        self.assertEqual(jkbms.uuid16("0xFFE1"), 0xFFE1)
        self.assertIsNone(jkbms.uuid16("6e400001-b5a3-f393-e0a9-e50e24dcca9e"))


def _frame_20s_in_32s_layout() -> bytes:
    """A 20S pack in the 32-cell layout, 289 mV out of balance.

    Numbers from a JK-BD6A20S15P (hw 20H, sw 20.25, 20S/50 Ah) capture: the
    24S summary block is all zero, the 32S block carries mask 0x000FFFFF,
    avg 3969 mV and delta 289 mV, and the old 250 mV bound rejected it.
    """
    frame = bytearray(300)
    frame[0:5] = bytes([0x55, 0xAA, 0xEB, 0x90, 0x02])
    cells = [3790, 4079] + [3973] * 18
    for i, mv in enumerate(cells):
        frame[6 + 2 * i : 8 + 2 * i] = mv.to_bytes(2, "little")
    frame[70:74] = (0x000FFFFF).to_bytes(4, "little")   # 20 enabled cells
    frame[74:76] = (3969).to_bytes(2, "little")         # average
    frame[76:78] = (289).to_bytes(2, "little")          # delta
    frame[144:146] = (295).to_bytes(2, "little", signed=True)   # MOS temp
    frame[150:154] = (79374).to_bytes(4, "little")      # pack voltage
    frame[158:162] = (0).to_bytes(4, "little", signed=True)     # current
    frame[162:164] = (295).to_bytes(2, "little", signed=True)   # T1
    frame[164:166] = (296).to_bytes(2, "little", signed=True)   # T2
    frame[173] = 85                                     # SOC
    frame[174:178] = (42701).to_bytes(4, "little")      # remaining
    frame[178:182] = (50000).to_bytes(4, "little")      # full
    frame[182:186] = (101).to_bytes(4, "little")        # cycles
    frame[190] = 100                                    # SOH
    frame[198] = 1                                      # charge MOS
    frame[199] = 1                                      # discharge MOS
    frame[299] = jkbms.checksum(frame[:299])
    return bytes(frame)


class DecodeTests(unittest.TestCase):
    def test_24s_cell_info(self):
        st = jkbms.parse_cell_info(CELL_INFO_24S)
        self.assertEqual(st.variant, "JK02_24S")
        self.assertAlmostEqual(st.voltage, 53.251)
        self.assertAlmostEqual(st.soc, 84)
        self.assertAlmostEqual(st.remaining_ah, 68.494)
        self.assertAlmostEqual(st.full_ah, 81.0)
        self.assertEqual(st.cycles, 0)
        self.assertEqual(st.soh, 100)
        self.assertAlmostEqual(st.temp1, 19.0)
        self.assertAlmostEqual(st.temp2, 19.1)
        self.assertAlmostEqual(st.temp_mos, 21.0)
        self.assertEqual(len(st.cells), 24)
        self.assertAlmostEqual(st.cells[0], 3.327)
        self.assertAlmostEqual(st.cell_min, 3.327)
        self.assertAlmostEqual(st.cell_max, 3.329)
        self.assertAlmostEqual(st.cell_delta, 0.002)
        self.assertTrue(st.charging_mos)
        self.assertTrue(st.discharging_mos)

    def test_32s_layout(self):
        frame = bytearray(300)
        frame[0:5] = bytes([0x55, 0xAA, 0xEB, 0x90, 0x02])
        for i in range(32):
            mv = 3300 + i
            frame[6 + 2 * i : 8 + 2 * i] = mv.to_bytes(2, "little")
        frame[70:74] = (0xFFFFFFFF).to_bytes(4, "little")                 # enabled mask
        frame[74:76] = (3315).to_bytes(2, "little")                        # average cell
        frame[76:78] = (31).to_bytes(2, "little")                          # delta cell
        frame[144:146] = (305).to_bytes(2, "little", signed=True)          # MOS temp
        frame[150:154] = (53300).to_bytes(4, "little")                     # voltage
        frame[158:162] = (-1234).to_bytes(4, "little", signed=True)        # current
        frame[162:164] = (250).to_bytes(2, "little", signed=True)          # T1
        frame[164:166] = (260).to_bytes(2, "little", signed=True)          # T2
        frame[173] = 77                                                    # SOC
        frame[174:178] = (50500).to_bytes(4, "little")                     # remaining
        frame[178:182] = (60000).to_bytes(4, "little")                     # full
        frame[182:186] = (12).to_bytes(4, "little")                        # cycles
        frame[190] = 99                                                    # SOH
        frame[198] = 1                                                     # charge MOS
        frame[199] = 1                                                     # discharge MOS
        frame[299] = jkbms.checksum(frame[:299])

        self.assertTrue(jkbms.frame_is_valid(bytes(frame)))
        st = jkbms.parse_cell_info(bytes(frame))
        self.assertEqual(st.variant, "JK02_32S")
        self.assertEqual(len(st.cells), 32)
        self.assertAlmostEqual(st.voltage, 53.3)
        self.assertAlmostEqual(st.current, -1.234)
        self.assertAlmostEqual(st.soc, 77)
        self.assertAlmostEqual(st.remaining_ah, 50.5)
        self.assertAlmostEqual(st.full_ah, 60.0)
        self.assertEqual(st.cycles, 12)
        self.assertEqual(st.soh, 99)
        self.assertAlmostEqual(st.temp_mos, 30.5)
        self.assertAlmostEqual(st.temp1, 25.0)
        self.assertAlmostEqual(st.temp2, 26.0)

    def test_32s_layout_16s_pack(self):
        """A 16S pack in the 32S frame layout (BD6A24S6PD V20)."""
        self.assertTrue(jkbms.frame_is_valid(CELL_INFO_32S_16S))
        st = jkbms.parse_cell_info(CELL_INFO_32S_16S)
        self.assertEqual(st.variant, "JK02_32S")
        self.assertEqual(len(st.cells), 32)
        self.assertAlmostEqual(st.voltage, 58.234)
        self.assertAlmostEqual(st.current, 1.741)
        self.assertAlmostEqual(st.soc, 45)
        self.assertAlmostEqual(st.remaining_ah, 14.341)
        self.assertAlmostEqual(st.full_ah, 32.0)
        self.assertEqual(st.cycles, 0)
        self.assertEqual(st.soh, 100)
        self.assertAlmostEqual(st.temp1, -200.0)
        self.assertAlmostEqual(st.temp2, 18.4)
        self.assertAlmostEqual(st.temp_mos, 23.6)
        self.assertEqual(sum(1 for v in st.cells if v > 0), 16)
        self.assertAlmostEqual(st.cell_min, 3.639)
        self.assertAlmostEqual(st.cell_max, 3.641)
        self.assertAlmostEqual(st.cell_delta, 0.002)
        self.assertTrue(st.charging_mos)
        self.assertTrue(st.discharging_mos)

    def test_20s_pack_in_32s_layout_with_289mv_delta(self):
        """A badly balanced 20S pack must still be recognised as 32S.

        The old delta bound (250 mV) rejected the 32S summary block, the old
        fallback then read bytes 60..61 (zero here) and picked 24S, so voltage
        decoded as 0.372 V and every frame was dropped by the firmware.
        """
        frame = _frame_20s_in_32s_layout()
        self.assertTrue(jkbms.frame_is_valid(frame))
        st = jkbms.parse_cell_info(frame)
        self.assertEqual(st.variant, "JK02_32S")
        self.assertAlmostEqual(st.voltage, 79.374)
        self.assertAlmostEqual(st.current, 0.0)
        self.assertAlmostEqual(st.soc, 85)
        self.assertAlmostEqual(st.remaining_ah, 42.701)
        self.assertAlmostEqual(st.full_ah, 50.0)
        self.assertEqual(st.cycles, 101)
        self.assertEqual(st.soh, 100)
        self.assertAlmostEqual(st.temp1, 29.5)
        self.assertAlmostEqual(st.temp2, 29.6)
        self.assertAlmostEqual(st.temp_mos, 29.5)
        self.assertEqual(len(st.cells), 32)
        self.assertEqual(sum(1 for v in st.cells if v > 0), 20)
        self.assertAlmostEqual(st.cell_min, 3.790)
        self.assertAlmostEqual(st.cell_max, 4.079)
        self.assertAlmostEqual(st.cell_delta, 0.289)
        self.assertTrue(st.charging_mos)
        self.assertTrue(st.discharging_mos)

    def test_layout_fallback_uses_cell_count(self):
        """When both summary blocks are unusable, the bitmask decides."""
        frame = bytearray(_frame_20s_in_32s_layout())
        frame[74:76] = (0).to_bytes(2, "little")   # avg -> 0 breaks the 32S score
        frame[299] = jkbms.checksum(frame[:299])
        self.assertEqual(jkbms.detect_variant(bytes(frame)), "JK02_32S")

    def test_device_info(self):
        info = jkbms.parse_device_info(DEVICE_INFO)
        self.assertEqual(info["model"], "JK-B2A24S15P")
        self.assertEqual(info["hardware_version"], "10.XW")
        self.assertEqual(info["software_version"], "10.07")
        self.assertEqual(info["uptime_s"], 110400)
        self.assertEqual(info["power_on_count"], 6)
        self.assertEqual(info["manufacturing_date"], "220407")

    def test_assembler_handles_split_and_garbage(self):
        fa = jkbms.FrameAssembler()
        blob = b"\x00" * 7 + CELL_INFO_24S
        out = []
        for off in range(0, len(blob), 128):
            out.extend(fa.feed(blob[off : off + 128]))
        self.assertEqual(len(out), 1)
        self.assertEqual(out[0], CELL_INFO_24S)

    def test_bad_crc_is_dropped(self):
        broken = bytearray(CELL_INFO_24S)
        broken[100] ^= 0xFF
        fa = jkbms.FrameAssembler()
        self.assertEqual(fa.feed(bytes(broken)), [])

    def test_request_frames(self):
        req = jkbms.build_request(jkbms.CMD_CELL_INFO)
        self.assertEqual(len(req), 20)
        self.assertEqual(req[:5], b"\xAA\x55\x90\xEB\x96")
        self.assertEqual(req[19], 0x10)
        self.assertEqual(
            jkbms.build_request(jkbms.CMD_DEVICE_INFO)[19], 0x11
        )

    def test_unit_checksum(self):
        self.assertEqual(jkbms.checksum(b"\x01\x02\x03"), 6)
        self.assertEqual(jkbms.checksum(b"\xff\xff"), 0xFE)


if __name__ == "__main__":
    unittest.main()
