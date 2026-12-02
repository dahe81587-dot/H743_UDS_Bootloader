import ctypes
import contextlib
import io
import json
import re
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest.mock import Mock, patch

from flasher.core import (APP_BASE, APP_SIZE, FlashError, Frame, Image, IsoTp,
                          NegativeResponse, Programmer, Recorder, TransportTimeout,
                          UdsClient, development_key)
from flasher.gui_workflow import build_command, default_records_dir, inspect_selection, save_channel_config
from flasher.zlg import BoardInfo, CanObject, ErrorInfo, InitConfig, ZlgBus, dll_bits
from tests.simulated_ecu import Capture, SimulatedEcu
from uds_flasher import claim_boot, parser as cli_parser, source_fingerprints

ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT.parents[1]


def sample(size=1024):
    data = bytearray((i * 13 + 7) & 255 for i in range(size))
    struct.pack_into("<II", data, 0, 0x24080000, APP_BASE + 9)
    return Image(Path("synthetic.bin"), bytes(data), zlib.crc32(data) & 0xFFFFFFFF,
                 "synthetic-test-only", 0x24080000, APP_BASE + 9)


class ScriptBus:
    def __init__(self, frames):
        self.frames = list(frames)
        self.sent = []

    def send(self, frame):
        self.sent.append(frame)

    def recv(self, timeout):
        return self.frames.pop(0) if self.frames else None


def rx(data, **fields):
    return Frame(0x7E8, bytes.fromhex(data), **fields)


class ContractTests(unittest.TestCase):
    def test_gui_preflight_and_command_reuse_existing_cli(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            image_path = folder / "application.bin"
            image_path.write_bytes(sample().data)
            dll_path = folder / "ControlCAN.dll"
            payload = bytearray(134)
            payload[:2] = b"MZ"
            struct.pack_into("<I", payload, 0x3C, 128)
            payload[128:132] = b"PE\0\0"
            struct.pack_into("<H", payload, 132, 0x8664 if struct.calcsize("P") == 8 else 0x14C)
            dll_path.write_bytes(payload)
            image, bits = inspect_selection(image_path, dll_path)
            self.assertEqual(bits, struct.calcsize("P") * 8)
            config = save_channel_config(1, folder)
            self.assertEqual(json.loads(config.read_text(encoding="utf-8"))["channel"], 1)
            command = build_command("flash", image, dll_path, config, folder)
            self.assertEqual(command[command.index("--config") + 1], str(config))
            self.assertEqual(command[command.index("--dll") + 1], str(dll_path.resolve()))
            self.assertIn(str(image.path), command)
            self.assertNotIn("--step", command)
            self.assertNotIn("--wrong-crc", command)
            probe = build_command("probe", None, dll_path, config, folder)
            self.assertNotIn(str(image.path), probe)
            device = build_command("list-device", None, dll_path, config, folder)
            self.assertEqual(device[-1], "list-device")
            self.assertNotIn("--entry-wait", device)
            advanced = build_command("flash", image, dll_path, config, folder, 60, True)
            self.assertEqual(advanced[-3:], ["--entry-wait", "60", "--no-reset"])
            args = cli_parser().parse_args(advanced[6:])
            self.assertEqual(args.command, "flash")
            self.assertEqual(args.image, image.path)
            self.assertEqual(args.entry_wait, 60)
            self.assertTrue(args.no_reset)

    def test_gui_rejects_unselected_image_and_invalid_channel(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            with self.assertRaises(FlashError):
                save_channel_config(2, folder)
            with self.assertRaises(FlashError):
                build_command("flash", None, folder / "ControlCAN.dll", folder / "config.json", folder)
            with self.assertRaises(FlashError):
                build_command("probe", None, folder / "ControlCAN.dll", folder / "config.json", folder, 30, True)

    def test_frozen_gui_uses_companion_exe_and_user_records(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            cli = folder / "cli" / "H743FlasherCLI.exe"
            cli.parent.mkdir()
            cli.write_bytes(b"test executable marker")
            with patch.object(sys, "frozen", True, create=True), \
                 patch("flasher.gui_workflow.ROOT", folder), \
                 patch.dict("os.environ", {"LOCALAPPDATA": str(folder)}):
                self.assertEqual(default_records_dir(), folder / "H743Flasher" / "records")
                command = build_command("doctor", None, folder / "ControlCAN.dll",
                                        folder / "config.json", folder)
                self.assertEqual(command[0], str(cli))
                self.assertEqual(command[-1], "doctor")
                self.assertNotIn("--entry-wait", command)
                device = build_command("list-device", None, folder / "ControlCAN.dll",
                                       folder / "config.json", folder)
                self.assertEqual(device[0], str(cli))
                self.assertEqual(device[-1], "list-device")
                cli.unlink()
                with self.assertRaises(FlashError):
                    build_command("probe", None, folder / "ControlCAN.dll",
                                  folder / "config.json", folder)

    def test_frozen_cli_fingerprints_exe_and_config(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            exe = folder / "H743FlasherCLI.exe"
            config = folder / "usbcan2.json"
            exe.write_bytes(b"binary")
            config.write_text("{}", encoding="utf-8")
            with patch.object(sys, "frozen", True, create=True), patch.object(sys, "executable", str(exe)):
                hashes = source_fingerprints(config)
            self.assertEqual(set(hashes), {str(exe.resolve()), str(config.resolve())})

    def test_app_handoff_requires_boot_identity_before_claim(self):
        client = Mock()
        client.identify.side_effect = [TransportTimeout("APP resetting"), "H743-UDS-BL-0.3", "H743-UDS-BL-0.3"]
        log = Capture()
        with contextlib.redirect_stdout(io.StringIO()):
            claim_boot(client, log, 1.0)
        self.assertEqual(client.enter.call_count, 3)
        self.assertEqual(client.identify.call_count, 3)
        self.assertTrue(all(0 < call.kwargs["max_wait_s"] <= 1.0 for call in client.enter.call_args_list))
        self.assertTrue(all(0 < call.kwargs["max_wait_s"] <= 1.0 for call in client.identify.call_args_list))

    def test_entry_budget_caps_single_pending_request(self):
        transport = Mock()
        transport.receive.side_effect = TransportTimeout("time budget")
        client = UdsClient(transport, Capture(), pending_limit=120.0)
        with self.assertRaises(TransportTimeout):
            client.enter(max_wait_s=0.02)
        self.assertGreater(transport.receive.call_args.args[0], 0)
        self.assertLessEqual(transport.receive.call_args.args[0], 0.02)

    def test_app_without_boot_identity_is_retried(self):
        client = Mock()
        client.identify.side_effect = [NegativeResponse(0x22, 0x11), "H743-UDS-BL-0.3", "H743-UDS-BL-0.3"]
        with contextlib.redirect_stdout(io.StringIO()):
            claim_boot(client, Capture(), 1.0)
        self.assertEqual(client.enter.call_count, 3)

    def test_boot_identity_does_not_imply_boot_programming_session(self):
        client = Mock()
        boot_programming = False

        def enter(max_wait_s):
            nonlocal boot_programming
            if client.enter.call_count == 2:
                boot_programming = True

        client.enter.side_effect = enter
        client.identify.return_value = "H743-UDS-BL-0.3"
        with contextlib.redirect_stdout(io.StringIO()):
            claim_boot(client, Capture(), 1.0)
        self.assertTrue(boot_programming)
        self.assertEqual(client.enter.call_count, 2)
        self.assertEqual(client.identify.call_count, 2)

    def test_wrong_boot_identity_stops_before_flash(self):
        client = Mock()
        client.identify.side_effect = FlashError("wrong Boot ID")
        with contextlib.redirect_stdout(io.StringIO()), self.assertRaises(FlashError):
            claim_boot(client, Capture(), 1.0)
        client.enter.assert_called_once()

    def test_contract_matches_c(self):
        header = (PROJECT / "Shared/Inc/boot_contract.h").read_text(encoding="utf-8")
        for symbol, value in (("APP_FLASH_BASE_ADDRESS", APP_BASE), ("APP_FLASH_SIZE_BYTES", APP_SIZE)):
            found = re.search(rf"#define\s+{symbol}\s+\(?0x([0-9A-Fa-f]+)", header)
            self.assertIsNotNone(found)
            self.assertEqual(int(found[1], 16), value)
        source = (PROJECT / "H743_UDS_Boot/App/Src/uds_server.c").read_text(encoding="utf-8")
        self.assertIn('"H743-UDS-BL-0.3"', source)
        self.assertIn("0xC3A5F17DUL", source)
        self.assertIn("0x13579BDFUL", source)
        can = (PROJECT / "H743_UDS_Boot/App/Inc/can_if.h").read_text(encoding="utf-8")
        self.assertRegex(can, r"CAN_IF_REQUEST_ID\s+\(0x7E0U\)")
        self.assertRegex(can, r"CAN_IF_RESPONSE_ID\s+\(0x7E8U\)")

    def test_key_known_vector(self):
        self.assertEqual(development_key(0x12345678), 0xDC2B1EC7)
        self.assertEqual(zlib.crc32(b"123456789") & 0xFFFFFFFF, 0xCBF43926)

    def test_image_preflight_and_exact_crc(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "image.bin"
            path.write_bytes(sample(255).data)
            image = Image.load(path)
            self.assertEqual(len(image.data), 255)
            self.assertEqual(image.crc, zlib.crc32(image.data) & 0xFFFFFFFF)
            self.assertNotEqual(image.crc, zlib.crc32(image.data + b"\xFF") & 0xFFFFFFFF)

    def test_invalid_vectors(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "bad.bin"
            for msp, reset in ((0x24000040, APP_BASE + 9), (0x20000000, APP_BASE + 9),
                               (0x24080001, APP_BASE + 9), (0x24080000, 0x08000101),
                               (0x24080000, APP_BASE + 8), (0x24080000, APP_BASE + 1025)):
                data = bytearray(sample().data)
                struct.pack_into("<II", data, 0, msp, reset)
                path.write_bytes(data)
                with self.assertRaises(FlashError):
                    Image.load(path)

    def test_bad_size_and_format(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "small.bin"
            path.write_bytes(bytes(31))
            with self.assertRaises(FlashError):
                Image.load(path)
            with self.assertRaises(FlashError):
                Image.load(Path(directory) / "image.hex")

    def test_abi(self):
        self.assertEqual([ctypes.sizeof(t) for t in (CanObject, InitConfig, BoardInfo, ErrorInfo)], [24, 16, 80, 8])
        self.assertEqual(CanObject.Data.offset, 13)
        self.assertEqual(BoardInfo.Reserved.offset, 72)

    def test_pe_bits(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "fixture.dll"
            for machine, bits in ((0x14C, 32), (0x8664, 64)):
                data = bytearray(134)
                data[:2] = b"MZ"
                struct.pack_into("<I", data, 0x3C, 128)
                data[128:132] = b"PE\0\0"
                struct.pack_into("<H", data, 132, machine)
                path.write_bytes(data)
                self.assertEqual(dll_bits(path), bits)
            path.write_bytes(b"invalid")
            with self.assertRaises(FlashError):
                dll_bits(path)

    def test_log_preserves_existing_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "log.jsonl"
            recorder = Recorder(path)
            recorder.event("test", text="中文")
            recorder.close()
            self.assertEqual(json.loads(path.read_text(encoding="utf-8"))["text"], "中文")
            with self.assertRaises(FileExistsError):
                Recorder(path)


class IsoTpTests(unittest.TestCase):
    def test_sf_send_receive_filter(self):
        bus = ScriptBus([Frame(0x123, b"\x02\x50\x02"), rx("02 50 02", extended=True), rx("02 50 02")])
        tp = IsoTp(bus, Capture())
        tp.send(b"\x10\x02")
        self.assertEqual(bus.sent[0].data, bytes.fromhex("02 10 02 00 00 00 00 00"))
        self.assertEqual(tp.receive(0.01), b"\x50\x02")

    def test_tx_bs_and_sn_wrap(self):
        bus = ScriptBus([rx("30 08 00")] * 5)
        tp = IsoTp(bus, Capture(), tx_gap_s=0)
        payload = bytes(range(256))
        tp.send(payload)
        self.assertEqual(bus.sent[0].data[:2], b"\x11\x00")
        self.assertEqual(bus.sent[16].data[0], 0x20)
        assembled = bus.sent[0].data[2:] + b"".join(f.data[1:] for f in bus.sent[1:])
        self.assertEqual(assembled[:256], payload)

    def test_receive_ff_cf_bs(self):
        data = bytes(range(130))
        frames = [Frame(0x7E8, bytes([0x10, 130]) + data[:6])]
        for index, offset in enumerate(range(6, len(data), 7), 1):
            frames.append(Frame(0x7E8, bytes([0x20 | (index & 15)]) + data[offset:offset + 7]))
        bus = ScriptBus(frames)
        self.assertEqual(IsoTp(bus, Capture()).receive(0.01), data)
        self.assertEqual(len(bus.sent), 3)
        self.assertEqual(bus.sent[0].data[:3], b"\x30\x08\x01")

    def test_bad_cf_sn(self):
        bus = ScriptBus([rx("10 08 00 01 02 03 04 05"), rx("22 06 07")])
        with self.assertRaisesRegex(FlashError, "错序"):
            IsoTp(bus, Capture()).receive(0.01)

    def test_malformed_frames(self):
        for frames in ([rx("08 01 02")], [rx("00")], [rx("10 07 00 01 02 03 04 05")],
                       [rx("21 01")], [rx("10 08 00 01 02 03 04 05"), rx("21 06")]):
            with self.subTest(frames=frames), self.assertRaises(FlashError):
                IsoTp(ScriptBus(frames), Capture()).receive(0.01)

    def test_fc_overflow_wait_and_reserved(self):
        for frames in ([rx("32 00 00")], [rx("31 00 00")] * 4, [rx("33 00 00")], [rx("30 00 80")]):
            with self.subTest(frames=frames), self.assertRaises(FlashError):
                IsoTp(ScriptBus(frames), Capture()).send(bytes(8))
        bus = ScriptBus([rx("31 00 00"), rx("30 00 00")])
        IsoTp(bus, Capture()).send(bytes(8))
        self.assertEqual(len(bus.sent), 2)

    def test_timeout(self):
        with self.assertRaises(TransportTimeout):
            IsoTp(ScriptBus([]), Capture()).receive(0.002)
        with self.assertRaises(TransportTimeout):
            IsoTp(ScriptBus([]), Capture(), timeout=0.002).send(bytes(8))

    def test_stmin(self):
        self.assertEqual(IsoTp.separation(0xF1), 0.0001)
        self.assertEqual(IsoTp.separation(0x7F), 0.127)
        with self.assertRaises(FlashError):
            IsoTp.separation(0xFA)
        with patch("flasher.core.time.sleep") as sleep:
            IsoTp(ScriptBus([rx("30 00 00")]), Capture()).send(bytes(8))
            sleep.assert_called_once_with(0.001)


class AdapterAndCliTests(unittest.TestCase):
    def bus(self):
        # 不运行构造/加载DLL；只验证调用顺序、返回码及打包，不能代替原厂ABI实测。
        bus = ZlgBus.__new__(ZlgBus)
        bus.device, bus.index, bus.channel = 4, 0, 0
        bus.opened = bus.started = False
        bus.pending, bus.directory = [], Mock()
        bus.config = InitConfig(0, 0xFFFFFFFF, 0, 1, 0, 28, 0)
        bus.api = Mock()
        for name in ("VCI_OpenDevice", "VCI_InitCAN", "VCI_ClearBuffer", "VCI_StartCAN", "VCI_ReadErrInfo"):
            getattr(bus.api, name).return_value = 1

        def info(device, index, pointer):
            ctypes.cast(pointer, ctypes.POINTER(BoardInfo)).contents.can_Num = 2
            return 1

        bus.api.VCI_ReadBoardInfo.side_effect = info
        return bus

    def test_open_close_order(self):
        bus = self.bus()
        self.assertEqual(bus.open()["channels"], 2)
        bus.close()
        self.assertEqual([call[0] for call in bus.api.method_calls], ["VCI_OpenDevice", "VCI_ReadBoardInfo", "VCI_InitCAN", "VCI_ClearBuffer", "VCI_StartCAN", "VCI_ResetCAN", "VCI_CloseDevice"])

    def test_init_failure_cleans_up(self):
        bus = self.bus()
        bus.api.VCI_InitCAN.return_value = 0
        with self.assertRaises(FlashError):
            bus.open()
        bus.api.VCI_StartCAN.assert_not_called()
        bus.api.VCI_CloseDevice.assert_called_once_with(4, 0)
        self.assertFalse(bus.opened)

    def test_transmit_object_and_return_code(self):
        bus = self.bus()
        bus.started = True

        def transmit(device, index, channel, pointer, count):
            obj = ctypes.cast(pointer, ctypes.POINTER(CanObject)).contents
            self.assertEqual((obj.ID, obj.DataLen, obj.SendType, obj.ExternFlag), (0x7E0, 8, 0, 0))
            self.assertEqual(bytes(obj.Data), bytes.fromhex("02 10 02 00 00 00 00 00"))
            return 1

        bus.api.VCI_Transmit.side_effect = transmit
        bus.send(Frame(0x7E0, bytes.fromhex("02 10 02 00 00 00 00 00")))
        bus.api.VCI_Transmit.side_effect = None
        bus.api.VCI_Transmit.return_value = 0
        with self.assertRaises(FlashError):
            bus.send(Frame(0x7E0, bytes(8)))

    def test_receive_driver_error(self):
        bus = self.bus()
        bus.api.VCI_Receive.return_value = 0xFFFFFFFF
        with self.assertRaises(FlashError):
            bus.recv(0.01)

    def test_cli_no_dll_and_invalid_config_never_opens(self):
        import uds_flasher
        with patch("uds_flasher.BUNDLED_DLL", Path("missing-bundled-ControlCAN.dll")), \
             patch("uds_flasher.ZlgBus") as bus, contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(uds_flasher.main(["doctor"]), 2)
            self.assertEqual(uds_flasher.main(["probe"]), 1)
            bus.assert_not_called()
            with tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "bad.json"
                for key, value in (("channel", True), ("host_p2_s", float("nan")), ("request_id", 0x800), ("timing1", 1)):
                    config = json.loads((ROOT / "config/usbcan2.json").read_text())
                    config[key] = value
                    path.write_text(json.dumps(config), encoding="utf-8")
                    self.assertEqual(uds_flasher.main(["--config", str(path), "doctor"]), 1)
            bus.assert_not_called()


class UdsTests(unittest.TestCase):
    def test_pending_consumed_without_resend(self):
        transport = Mock()
        transport.receive.side_effect = [b"\x7F\x31\x78", b"\x7F\x31\x78", b"\x71\x01\xFF\x00"]
        client = UdsClient(transport, Capture())
        self.assertEqual(client.request(b"\x31\x01\xFF\x00"), b"\x71\x01\xFF\x00")
        transport.send.assert_called_once()

    def test_erase_first_response_grace_is_limited_to_this_request(self):
        transport = Mock()
        transport.receive.side_effect = [b"\x7F\x31\x78", b"\x71\x01\xFF\x00"]
        client = UdsClient(transport, Capture(), host_p2=0.2)
        self.assertEqual(client.request(b"\x31\x01\xFF\x00", first_response_timeout_s=30.0),
                         b"\x71\x01\xFF\x00")
        self.assertAlmostEqual(transport.receive.call_args_list[0].args[0], 30.0, delta=0.1)
        self.assertAlmostEqual(transport.receive.call_args_list[1].args[0], client.p2star, delta=0.1)
        transport.send.assert_called_once()

    def test_no_retry_on_write_timeout_or_nrc(self):
        for error in (TransportTimeout("timeout"),):
            transport = Mock()
            transport.receive.side_effect = error
            with self.assertRaises(TransportTimeout):
                UdsClient(transport, Capture()).request(b"\x36\x01\x00")
            transport.send.assert_called_once()
        transport = Mock()
        transport.receive.return_value = b"\x7F\x36\x73"
        with self.assertRaises(NegativeResponse):
            UdsClient(transport, Capture()).request(b"\x36\x01\x00")
        transport.send.assert_called_once()

    def test_mismatched_response(self):
        for response in (b"\x76\x01", b"\x7F\x36\x78", b"\x7F\x31"):
            transport = Mock()
            transport.receive.return_value = response
            with self.assertRaises(FlashError):
                UdsClient(transport, Capture()).request(b"\x31\x01\xFF\x00")

    def test_security_delay_only_seed_retries(self):
        transport = Mock()
        transport.receive.side_effect = [b"\x7F\x27\x37", b"\x67\x01\x12\x34\x56\x78", b"\x67\x02"]
        client = UdsClient(transport, Capture())
        client.wait = Mock()
        client.unlock()
        client.wait.assert_called_once_with(1.0)
        self.assertEqual([call.args[0][:2] for call in transport.send.call_args_list], [b"\x27\x01", b"\x27\x01", b"\x27\x02"])

    def test_security_key_failure_stops(self):
        transport = Mock()
        transport.receive.side_effect = [b"\x67\x01\x12\x34\x56\x78", b"\x7F\x27\x35"]
        with self.assertRaises(NegativeResponse):
            UdsClient(transport, Capture()).unlock()
        self.assertEqual(transport.send.call_count, 2)

    def test_identity_rejects_other_target(self):
        client = UdsClient(Mock(), Capture())
        client.read_did = Mock(return_value=b"different-device")
        with self.assertRaises(FlashError):
            client.identify()


class FullFlowTests(unittest.TestCase):
    def execute(self, image, **options):
        ecu = SimulatedEcu().start()
        log = Capture()
        try:
            client = UdsClient(IsoTp(ecu.pc, log, stmin=0, timeout=0.2, tx_gap_s=0), log)
            client.enter()
            client.identify()
            result = Programmer(client, log).flash(image, **options)
            return ecu, result, log
        finally:
            ecu.close()

    def test_complete_flow_20_cycles(self):
        for cycle in range(20):
            with self.subTest(cycle=cycle):
                image = sample(1025 + cycle)
                ecu, result, log = self.execute(image)
                self.assertEqual(bytes(ecu.data), image.data)
                self.assertTrue(ecu.committed)
                self.assertEqual(result["state"], "committed_reset_ack")
                self.assertFalse(result["app_execution_verified"])
                self.assertEqual(len([r for r in ecu.requests if r[0] == 0x31]), 1)
                self.assertEqual(len([r for r in ecu.requests if r[0] == 0x37]), 1)

    def test_bsc_wrap_and_final_partial_block(self):
        image = sample(66001)
        ecu, result, log = self.execute(image)
        self.assertEqual(ecu.bsc_history[254:258], [255, 0, 1, 2])
        self.assertEqual(bytes(ecu.data), image.data)
        self.assertEqual(result["blocks"], 260)

    def test_stop_after_erase(self):
        ecu, result, log = self.execute(sample(), stop_after_erase=True)
        self.assertEqual(result["state"], "intentional_stop_after_erase")
        self.assertFalse(ecu.committed)
        self.assertFalse(any(r[0] == 0x34 for r in ecu.requests))

    def test_stop_after_block(self):
        ecu, result, log = self.execute(sample(), stop_after_block=2)
        self.assertEqual(len(ecu.data), 508)
        self.assertFalse(ecu.committed)
        self.assertFalse(any(r[0] in (0x37, 0x11) for r in ecu.requests))

    def test_invalid_stop_block_cannot_commit(self):
        with self.assertRaises(FlashError):
            self.execute(sample(), stop_after_block=999)

    def test_wrong_crc_rejected(self):
        with self.assertRaises(NegativeResponse) as result:
            self.execute(sample(), wrong_crc=True)
        self.assertEqual(result.exception.nrc, 0x72)

    def test_no_reset(self):
        ecu, result, log = self.execute(sample(), reset=False)
        self.assertTrue(ecu.committed)
        self.assertFalse(any(r[0] == 0x11 for r in ecu.requests))

    def test_actual_app_bin_offline(self):
        path = PROJECT / "H743_UDS_AppDemo/Build/Stage7/Release/H743_UDS_AppDemo.bin"
        if not path.exists():
            self.skipTest("尚未构建AppDemo Release BIN")
        image = Image.load(path)
        ecu, result, log = self.execute(image)
        self.assertEqual(bytes(ecu.data), image.data)
        self.assertEqual(result["crc32"], f"0x{image.crc:08X}")
