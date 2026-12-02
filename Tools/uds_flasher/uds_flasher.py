"""PC 工具唯一命令行入口。使用 python uds_flasher.py --help。"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import math
import os
import platform
import queue
import sys
import threading
import time
from datetime import datetime, timezone
from pathlib import Path

from flasher.core import (APP_BASE, FlashError, Image, IsoTp, NegativeResponse,
                          Programmer, Recorder, TransportTimeout, UdsClient)
from flasher.zlg import BoardInfo, CanObject, ErrorInfo, InitConfig, ZlgBus, dll_bits
from flasher.gui_workflow import BUNDLED_DLL, ROOT, default_records_dir


def source_fingerprints(config_path: Path) -> dict[str, str]:
    """@brief 记录本次执行代码和配置的 SHA-256。
    @Pro 冻结后原始 .py 不在发行包外部，改为记录实际运行的 CLI EXE；源码模式保留原追溯方式。
    1. 选择 EXE 或源码列表；2. 加入本次配置；3. 逐文件计算摘要并返回。
    @param config_path 本次实际使用的配置路径。
    @return 路径到 SHA-256 的映射；读取失败时不进入 CAN 操作。
    """
    if getattr(sys, "frozen", False):
        paths = [Path(sys.executable).resolve(), config_path.resolve()]
    else:
        paths = [Path(__file__), config_path.resolve(), *sorted((ROOT / "flasher").glob("*.py"))]
    return {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in paths}


def parser():
    result = argparse.ArgumentParser(description="H743 UDS 上电刷写：原厂 USBCAN2 / classic500k / 7E0->7E8")
    result.add_argument("--config", type=Path, default=ROOT / "config/usbcan2.json")
    result.add_argument("--dll", type=Path, default=BUNDLED_DLL if BUNDLED_DLL.is_file() else None,
                        help="可选：更换内置原厂 ControlCAN.dll 的完整路径")
    result.add_argument("--log-dir", type=Path, default=default_records_dir())
    sub = result.add_subparsers(dest="command", required=True)
    sub.add_parser("doctor", help="只检查Python、配置、ABI与DLL；不打开设备、不发送CAN")
    sub.add_parser("list-device", help="打开选定USBCAN2并报告板卡信息；不发送诊断请求")
    inspect = sub.add_parser("inspect", help="离线检查APP BIN向量、长度、CRC与SHA256")
    inspect.add_argument("image", type=Path)
    probe = sub.add_parser("probe", help="上电捕获编程会话并读取Boot身份/DID；不擦除Flash")
    probe.add_argument("--entry-wait", type=float, default=30)
    trace = sub.add_parser("trace", help="仅记录原始CAN帧；不发送UDS，也不发送FC")
    trace.add_argument("--seconds", type=float, default=30)
    trace.add_argument("--listen-only", action="store_true", help="真正只听，不ACK；仅单PC+ECU时不能代替正常诊断")
    flash = sub.add_parser("flash", help="真实擦除并下载APP；选择此命令即请求执行破坏性刷写")
    flash.add_argument("image", type=Path)
    flash.add_argument("--entry-wait", type=float, default=30)
    flash.add_argument("--step", action="store_true", help="UDS操作之间暂停；每秒TesterPresent保活")
    flash.add_argument("--step-each-block", action="store_true", help="搭配--step，逐个0x36块暂停")
    flash.add_argument("--no-reset", action="store_true", help="提交后停留Boot供SWD读回；退出后不再保活")
    faults = flash.add_mutually_exclusive_group()
    faults.add_argument("--stop-after-erase", action="store_true", help="故障试验：擦除后主动停止，旧APP已丢失")
    faults.add_argument("--stop-after-block", type=int, help="故障试验：第N个块肯定响应后停止，不提交首块")
    faults.add_argument("--wrong-crc", action="store_true", help="故障试验：向0x37提交错误CRC；预期NRC而非成功")
    return result


def image_info(image):
    return {"file": str(image.path), "size": len(image.data), "address": f"0x{APP_BASE:08X}",
            "crc32": f"0x{image.crc:08X}", "sha256": image.sha256,
            "msp": f"0x{image.msp:08X}", "reset_handler": f"0x{image.reset_handler:08X}"}


def checkpoint(client, log, name):
    """输入线程只等键盘；主线程独占CAN并保活，禁止并行UDS事务。"""
    print(f"\n暂停：{name}\nEnter继续，q停止。ECU应自由运行，不能长时间SWD挂起。", flush=True)
    answers = queue.Queue()

    def read_answer():
        try:
            answers.put(input())
        except EOFError:
            answers.put("q")

    threading.Thread(target=read_answer, daemon=True).start()
    while True:
        try:
            answer = answers.get(timeout=1.0).strip().lower()
            if answer == "q":
                raise FlashError("操作者主动停止；若已擦除则必须重新执行完整刷写")
            log.event("checkpoint_continue", name=name)
            return
        except queue.Empty:
            client.keepalive()


def claim_boot(client, log, seconds):
    """@brief 在上电窗口或 APP 受控复位后取得真实 Boot 身份。
    @Pro APP 的 0x50 02 仅确认交接已启动，不能授权擦除。每次会话响应后必须
    读取 Boot 专属 F180；复位间隙可重试只读/无擦写请求，身份不匹配立即失败。
    1. 在限定时间内请求编程会话；
    2. 读取 Boot 身份后，再向 Boot 本身建立编程会话并复核身份；
    3. APP 不提供 F180 或复位间隙超时时，有限等待后重新探测；
    4. 每次请求使用入口剩余时间作为上限；总时间耗尽则失败，绝不进入擦除。
    """
    deadline = time.monotonic() + seconds
    print("等待Boot：可给ECU上电，或向运行中的APP请求受控切换。", flush=True)
    attempts = 0
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise FlashError("Boot身份验证超时；检查APP安全条件、受控复位和CAN链路，不自动擦除")
        attempts += 1
        try:
            client.enter(max_wait_s=remaining)
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TransportTimeout("Boot身份读取前等待时间已耗尽")
            # 初次 0x50 02 可能来自 APP；F180 只能证明此刻是 Boot，不能证明 Boot 已进入编程会话。
            client.identify(max_wait_s=remaining)
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TransportTimeout("Boot编程会话建立前等待时间已耗尽")
            client.enter(max_wait_s=remaining)
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TransportTimeout("Boot身份复核前等待时间已耗尽")
            print("已建立编程会话，Boot身份：" + client.identify(max_wait_s=remaining), flush=True)
            return
        except TransportTimeout:
            log.event("entry_retry", attempt=attempts, reason="transport_timeout")
        except NegativeResponse as error:
            if error.sid != 0x22 or error.nrc not in (0x11, 0x31, 0x7F):
                raise
            log.event("entry_retry", attempt=attempts, reason="app_has_no_boot_identity")
        if time.monotonic() >= deadline:
            raise FlashError("Boot身份验证超时；检查APP安全条件、受控复位和CAN链路，不自动擦除")
        time.sleep(0.05)


def main(argv=None):
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8")
    args = parser().parse_args(argv)
    recorder, bus = None, None
    try:
        if args.command == "inspect":
            print(json.dumps(image_info(Image.load(args.image)), ensure_ascii=False, indent=2))
            return 0
        config = json.loads(args.config.read_text(encoding="utf-8-sig"))
        expected = {"device_type", "device_index", "channel", "timing0", "timing1", "request_id",
                    "response_id", "rx_blocksize", "rx_stmin_ms", "isotp_timeout_s", "host_p2_s", "pending_limit_s"}
        if set(config) != expected:
            raise FlashError("配置字段必须与 config/usbcan2.json 完全一致；拒绝拼写错误或静默默认")
        integer_fields = expected - {"isotp_timeout_s", "host_p2_s", "pending_limit_s"}
        if any(type(config[key]) is not int for key in integer_fields):
            raise FlashError("设备/ID/BS/STmin必须是整数，不能用bool、小数或字符串")
        if any(type(config[key]) not in (int, float) or not math.isfinite(config[key])
               for key in expected - integer_fields):
            raise FlashError("协议时限必须为有限数值，拒绝NaN/Infinity")
        if (config["device_type"] != 4 or config["device_index"] < 0 or config["channel"] not in (0, 1)
                or config["device_index"] > 0xFFFFFFFF or config["timing0"] != 0 or config["timing1"] != 28):
            raise FlashError("此阶段合同只支持USBCAN2 type4、通道0/1、500k Timing0=00 Timing1=1C")
        # doctor 也必须先验证协议配置；无需打开设备。
        IsoTp(None, None, config["request_id"], config["response_id"], config["rx_blocksize"],
              config["rx_stmin_ms"], config["isotp_timeout_s"])
        UdsClient(None, None, config["host_p2_s"], config["pending_limit_s"])
        if args.command == "doctor":
            report = {"python": sys.version, "python_exe": sys.executable, "os": platform.platform(),
                      "python_bits": ctypes.sizeof(ctypes.c_void_p) * 8, "config": config,
                      "abi_sizes": [ctypes.sizeof(t) for t in (CanObject, InitConfig, BoardInfo, ErrorInfo)],
                      "dependencies": "Python标准库；不需要pip安装", "hardware_validated": False}
            if args.dll:
                report["dll"] = str(args.dll.resolve())
                report["dll_bits"] = dll_bits(args.dll)
                bus = ZlgBus(args.dll, **{k: config[k] for k in ("device_type", "device_index", "channel", "timing0", "timing1")})
                report["dll_exports_loaded"] = True
            else:
                report["dll_status"] = "未指定原厂ControlCAN.dll：真实设备联调未就绪"
            print(json.dumps(report, ensure_ascii=False, indent=2))
            return 0 if args.dll else 2
        if not args.dll:
            raise FlashError("未找到内置 ControlCAN.dll；请恢复工具的 vendor/ControlCANx64 目录或使用 --dll 指定原厂文件")
        if any(not math.isfinite(value) or value <= 0 for value in
               (getattr(args, "entry_wait", 1), getattr(args, "seconds", 1))):
            raise FlashError("等待时间必须大于0")
        image = None
        if args.command == "flash":
            image = Image.load(args.image)  # 文件错误必须在打开设备/擦除前暴露。
            if args.step_each_block and not args.step:
                raise FlashError("--step-each-block 必须搭配 --step")
            if args.stop_after_block is not None and args.stop_after_block < 1:
                raise FlashError("--stop-after-block 必须为正整数")
            # 超过理论最小块数也可能有效，实际协商后再准确检查。
            print(json.dumps(image_info(image), ensure_ascii=False, indent=2), flush=True)
            print("真实刷写将擦除旧APP及元数据；不会改写Boot区。请确保稳定供电。", flush=True)
        stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S_%fZ")
        logpath = args.log_dir.resolve() / f"{stamp}_{args.command}.jsonl"
        recorder = Recorder(logpath)
        recorder.event("run", command=args.command, config=config, python=sys.version,
                       source_hashes=source_fingerprints(args.config),
                       dll_sha256=hashlib.sha256(args.dll.read_bytes()).hexdigest(),
                       dll=str(args.dll.resolve()), image=image_info(image) if image else None,
                       step=getattr(args, "step", False), no_reset=getattr(args, "no_reset", False),
                       entry_wait=getattr(args, "entry_wait", None), faults={key: getattr(args, key, None)
                           for key in ("stop_after_erase", "stop_after_block", "wrong_crc")})
        print(f"验证记录：{logpath}", flush=True)
        bus = ZlgBus(args.dll, **{k: config[k] for k in ("device_type", "device_index", "channel", "timing0", "timing1")},
                     listen_only=getattr(args, "listen_only", False))
        info = bus.open()
        recorder.event("device", **info)
        if args.command == "list-device":
            print(json.dumps(info, ensure_ascii=False, indent=2))
        elif args.command == "trace":
            deadline = time.monotonic() + args.seconds
            while time.monotonic() < deadline:
                frame = bus.recv(0.02)
                if frame:
                    recorder.event("can", direction="rx", can_id=f"0x{frame.arbitration_id:03X}",
                                   data=frame.data.hex(" "), extended=frame.extended, remote=frame.remote)
            recorder.event("result", state="trace_complete", uds_sent=False)
        else:
            transport = IsoTp(bus, recorder, config["request_id"], config["response_id"],
                              config["rx_blocksize"], config["rx_stmin_ms"], config["isotp_timeout_s"])
            client = UdsClient(transport, recorder, config["host_p2_s"], config["pending_limit_s"])
            claim_boot(client, recorder, args.entry_wait)
            if args.command == "probe":
                dids = {f"0x{did:04X}": client.read_did(did).hex(" ")
                        for did in (0xF1A0, 0xF1A1, 0xF1A2, 0xF1A3, 0xF1A4)}
                print(json.dumps(dids, indent=2))
                recorder.event("result", state="probe_complete", dids=dids, flash_erased=False)
            else:
                def pause(name):
                    if args.step:
                        checkpoint(client, recorder, name)
                    else:
                        print(name, flush=True)

                def progress(done, total, block):
                    if block == 1 or block % 25 == 0 or done == total:
                        print(f"0x36：{done}/{total}字节，第{block}块", flush=True)

                result = Programmer(client, recorder, pause, progress).flash(
                    image, not args.no_reset, args.step_each_block, args.stop_after_erase,
                    args.stop_after_block, args.wrong_crc)
                recorder.event("result", **result)
                print(json.dumps(result, ensure_ascii=False, indent=2))
                print("APP真实启动仍需ST-LINK断点/运行信号验证；0x51不是启动证明。", flush=True)
        return 0
    except (FlashError, OSError, ValueError, TypeError, KeyError) as error:
        if recorder:
            recorder.event("failure", error=str(error), app_execution_verified=False,
                           recovery="若已擦除，请重新上电并完整刷写；不自动重发31/34/36/37")
        print(f"失败/未就绪：{error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        if recorder:
            recorder.event("failure", error="操作者Ctrl+C停止", app_execution_verified=False)
        print("已停止；已擦除/部分写入时需重新进行完整刷写。", file=sys.stderr)
        return 130
    finally:
        if bus:
            bus.close()
        if recorder:
            recorder.close()


if __name__ == "__main__":
    raise SystemExit(main())
