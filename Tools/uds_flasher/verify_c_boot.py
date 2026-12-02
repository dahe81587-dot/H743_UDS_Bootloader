"""重新编译独立C Boot模型，执行PC ISO-TP与实际C协议/镜像代码互操作。

不打开USBCAN2、不执行真实ECU Flash；每轮子进程代表独立模型上电。
"""
from __future__ import annotations

import argparse
import hashlib
import json
import queue
import subprocess
import sys
import threading
import time
from datetime import datetime, timezone
from pathlib import Path

from flasher.core import FlashError, Frame, Image, IsoTp, NegativeResponse, Programmer, Recorder, UdsClient
from tests.test_flasher import sample

ROOT = Path(__file__).resolve().parent
PROJECT = ROOT.parents[1]


class PipeBus:
    def __init__(self, exe):
        self.process = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, text=True, encoding="ascii", bufsize=1)
        self.queue = queue.Queue()
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        if self.queue.get(timeout=5) != "READY":
            raise FlashError("C模型未就绪")

    def _read(self):
        for line in self.process.stdout:
            value = line.strip()
            if value == "READY":
                self.queue.put(value)
            else:
                try:
                    canid, hexdata = value.split()
                    self.queue.put(Frame(int(canid, 16), bytes.fromhex(hexdata)))
                except ValueError:
                    self.queue.put(FlashError(f"C模型异常stdout：{value}"))
        self.queue.put(FlashError("C模型输出管道已关闭"))

    def send(self, frame):
        try:
            self.process.stdin.write(f"{frame.arbitration_id:03X} {frame.data.hex()}\n")
            self.process.stdin.flush()
        except (OSError, ValueError) as error:
            raise FlashError("C模型发送管道已关闭") from error

    def recv(self, timeout):
        try:
            result = self.queue.get(timeout=timeout)
            if isinstance(result, Exception):
                raise result
            return result
        except queue.Empty:
            return None

    def close(self, wait_for_reset=False):
        if wait_for_reset:
            # PC收齐51时，C主循环尚需下一轮处理Tx完成；不能马上QUIT抢在复位前退出。
            try:
                self.process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                pass
        if self.process.poll() is None:
            try:
                self.process.stdin.write("QUIT\n")
                self.process.stdin.flush()
            except OSError:
                pass  # C可能刚完成下一轮复位并关闭输入；由退出码/报告判定。
        try:
            code = self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
            raise FlashError("C模型无法停止")
        diagnostic = self.process.stderr.read()
        self.reader.join(1)
        self.process.stdin.close()
        self.process.stdout.close()
        self.process.stderr.close()
        if code != 0:
            raise FlashError(f"C模型退出码{code}：{diagnostic}")
        return json.loads(diagnostic.strip().splitlines()[-1])


def main():
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=Path("C:/ClionToolchains/mingw64/bin/gcc.exe"))
    parser.add_argument("--cycles", type=int, default=2)
    args = parser.parse_args()
    if args.cycles < 1:
        parser.error("cycles必须为正数")
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S_%fZ")
    folder = ROOT / "records" / f"c_boot_{stamp}"
    folder.mkdir(parents=True)
    exe = folder / "c_boot_bridge.exe"
    host = PROJECT / "Tests/host"
    app = PROJECT / "H743_UDS_Boot/App"
    port = PROJECT / "H743_UDS_Boot/Middleware/Port"
    includes = [host / "stage4_stubs", PROJECT / "ThirdParty/iso14229", PROJECT / "Shared/Inc",
                PROJECT / "H743_UDS_Boot/Core/Inc", app / "Inc", port / "Inc"]
    sources = [ROOT / "tests/c_boot_bridge.c", app / "Src/update_manager.c", app / "Src/crc32.c",
               port / "Src/iso14229_stm32_fdcan.c", port / "Src/uds_request_guard.c"]
    command = [str(args.compiler), "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-format", "-g",
               "-DUDS_SYS=0", "-DUDS_CUSTOM_MILLIS=1", "-DUDS_TP_MTU=256"]
    command += ["-I" + str(path) for path in includes] + [str(path) for path in sources] + ["-lwinmm", "-o", str(exe)]
    report = {"kind": "pc-isotp-to-real-c-boot-model", "hardware_validated": False,
              "actual_app_executed": False, "cases": [], "passed": False, "compiler_command": command}
    try:
        files = sources + [host / "test_stage6_image.c", PROJECT / "H743_UDS_Boot/Core/Src/image_manager.c",
                           app / "Src/uds_server.c", app / "Src/uds_runtime.c", port / "Src/iso14229_vendor_build.c",
                           PROJECT / "ThirdParty/iso14229/iso14229.c", Path(__file__), ROOT / "tests/test_flasher.py"]
        files += [path for directory in includes for path in directory.glob("*.h")]
        files += list((ROOT / "flasher").glob("*.py"))
        # 在执行前取指纹，避免运行结束时把中途改动冒充本轮输入。
        report["sources"] = {str(path.relative_to(PROJECT)): hashlib.sha256(path.read_bytes()).hexdigest() for path in files}
        built = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", errors="replace")
        (folder / "build.log").write_text(built.stdout + built.stderr, encoding="utf-8")
        if built.returncode:
            raise FlashError(f"C模型编译失败：{built.stderr}")
        image = Image.load(PROJECT / "H743_UDS_AppDemo/Build/Stage7/Release/H743_UDS_AppDemo.bin")
        report["image"] = {"path": str(image.path), "size": len(image.data), "crc32": f"0x{image.crc:08X}", "sha256": image.sha256}
        report["model_exe_sha256"] = hashlib.sha256(exe.read_bytes()).hexdigest()
        cases = [(f"full_{cycle + 1}", image, {}) for cycle in range(args.cycles)]
        cases += [("bsc_wrap", sample(66001), {}), ("after_erase", image, {"stop_after_erase": True}),
                  ("after_block_2", image, {"stop_after_block": 2}), ("wrong_crc", image, {"wrong_crc": True})]
        for name, selected, options in cases:
            print("C Boot model: " + name, flush=True)
            log, bus = Recorder(folder / f"{name}.jsonl"), PipeBus(exe)
            result, expected_nrc = None, None
            try:
                client = UdsClient(IsoTp(bus, log), log)
                client.enter()
                client.identify()
                try:
                    result = Programmer(client, log).flash(selected, **options)
                    if name == "wrong_crc":
                        raise FlashError("C模型意外接受错误CRC")
                except NegativeResponse as error:
                    if name != "wrong_crc" or error.nrc != 0x72:
                        raise
                    expected_nrc = error.nrc
                log.event("result", case=name, result=result, expected_nrc=expected_nrc)
            finally:
                model = bus.close(wait_for_reset=bool(result and result.get("reset_ack_received")))
                log.close()
            expected_valid = not options
            if model["image_admission_valid"] != expected_valid or not model["boot_model_unchanged"]:
                raise FlashError(f"C模型启动准入不符合预期：{name}: {model}")
            if expected_valid and model["model_resets"] != 1:
                raise FlashError("完整提交后没有观察到C复位桩调用")
            events = [json.loads(line) for line in (folder / f"{name}.jsonl").read_text(encoding="utf-8").splitlines()]
            pending_count = sum(item["kind"] == "pending" for item in events)
            erase_requests = sum(item["kind"] == "uds" and item.get("direction") == "tx"
                                 and item.get("data", "").startswith("31 ") for item in events)
            if pending_count < 1 or erase_requests != 1:
                raise FlashError("未证明C端长擦除78被消费且31只发送一次")
            report["cases"].append({"name": name, "passed": True, "result": result,
                                    "expected_nrc": expected_nrc, "model": model,
                                    "pending_count": pending_count, "erase_request_count": erase_requests})
        report["passed"] = True
    except (FlashError, OSError, ValueError, KeyError, TypeError, queue.Empty) as error:
        report["error"] = str(error)
        print(str(error), flush=True)
    finally:
        (folder / "result.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(folder, flush=True)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
