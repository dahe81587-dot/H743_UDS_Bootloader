"""镜像合同、分层日志、ISO-TP 和单事务 UDS 客户端。

范围：11-bit normal addressing、8-byte classic CAN、12-bit ISO-TP 长度。
只使用标准库，便于在台架上逐步阅读；不支持 CAN FD、扩展寻址、并行请求。
"""
from __future__ import annotations

import hashlib
import json
import struct
import time
import zlib
from dataclasses import dataclass
from pathlib import Path

APP_BASE = 0x08020000
APP_SIZE = 0x001C0000
BOOT_ID = b"H743-UDS-BL-0.3"


class FlashError(Exception):
    """可向操作者解释的驱动、协议或刷写错误。"""


class TransportTimeout(FlashError):
    pass


class NegativeResponse(FlashError):
    def __init__(self, sid: int, nrc: int):
        self.sid, self.nrc = sid, nrc
        super().__init__(f"UDS SID=0x{sid:02X}, NRC=0x{nrc:02X}; 未自动重发写操作")


@dataclass(frozen=True)
class Frame:
    arbitration_id: int
    data: bytes
    extended: bool = False
    remote: bool = False


@dataclass(frozen=True)
class Image:
    path: Path
    data: bytes
    crc: int
    sha256: str
    msp: int
    reset_handler: int

    @classmethod
    def load(cls, path: Path) -> "Image":
        """@brief 在擦除前拒绝错误镜像。
        @Pro BIN 无地址信息，因此固定下载地址并检查向量，防止把 Boot BIN 当 APP。
        CRC 只覆盖文件实际字节，不包含 Flash Word 尾部的 FF 填充。
        """
        if path.suffix.lower() != ".bin":
            raise FlashError("仅接受链接于 0x08020000 的原始 .bin；不接受 ELF/HEX")
        data = path.read_bytes()
        if not 32 <= len(data) <= APP_SIZE:
            raise FlashError(f"镜像长度 {len(data)} 不在 32..{APP_SIZE} 内")
        msp, reset = struct.unpack_from("<II", data)
        ram = ((0x20000000, 0x20020000), (0x24000040, 0x24080000),
               (0x30000000, 0x30048000), (0x38000000, 0x38010000))
        if msp & 7 or not any(lo < msp <= hi for lo, hi in ram):
            raise FlashError(f"非法初始 MSP 0x{msp:08X}；与 ImageManager 相同的边界检查")
        if not reset & 1 or not APP_BASE <= (reset & ~1) < APP_BASE + len(data):
            raise FlashError(f"非法 Reset_Handler 0x{reset:08X}；必须在本 APP 镜像内且为 Thumb")
        return cls(path.resolve(), data, zlib.crc32(data) & 0xFFFFFFFF,
                   hashlib.sha256(data).hexdigest(), msp, reset)


def development_key(seed: int) -> int:
    """@brief 精确镜像 UdsServer_CalculateDevelopmentKey；仅开发联调，非安全认证。"""
    mixed = (seed ^ 0xC3A5F17D) & 0xFFFFFFFF
    rotated = ((mixed << 7) | (mixed >> 25)) & 0xFFFFFFFF
    return (rotated + 0x13579BDF) & 0xFFFFFFFF


class Recorder:
    """逐帧 CAN、完整 UDS PDU、阶段与结果共用一个时间轴。"""
    def __init__(self, path: Path):
        path.parent.mkdir(parents=True, exist_ok=True)
        # x 模式禁止覆盖已有验证证据。
        self.file = path.open("x", encoding="utf-8")
        self.start = time.monotonic()

    def event(self, kind: str, **fields):
        item = {"utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "elapsed_s": round(time.monotonic() - self.start, 6),
                "kind": kind, **fields}
        self.file.write(json.dumps(item, ensure_ascii=False) + "\n")
        if kind != "can":
            self.file.flush()

    def close(self):
        self.file.close()


class IsoTp:
    """同步、单接收者 ISO-TP；bus.send(Frame) / bus.recv(timeout)->Frame|None。

    @Pro 所有接收都在当前事务内完成，trace/保活不启动第二个 CAN 消费者，避免偷走 FC。
    超时/错序立即结束事务；刷写层不得猜测是否写成功并重发。
    """
    def __init__(self, bus, log, request_id=0x7E0, response_id=0x7E8,
                 blocksize=8, stmin=1, timeout=1.0, tx_gap_s=0.001):
        if not (0 <= request_id <= 0x7FF and 0 <= response_id <= 0x7FF
                and request_id != response_id):
            raise FlashError("CAN ID 必须是不同的 11-bit 标准帧 ID")
        if not 0 <= blocksize <= 255 or not 0 <= stmin <= 127 or timeout <= 0:
            raise FlashError("接收 BS/STmin/ISO-TP 超时配置非法")
        self.bus, self.log = bus, log
        self.txid, self.rxid = request_id, response_id
        self.bs, self.stmin, self.timeout = blocksize, stmin, timeout
        self.tx_gap_s = tx_gap_s

    def _send(self, data: bytes):
        frame = Frame(self.txid, data.ljust(8, b"\0"))
        self.bus.send(frame)
        self.log.event("can", direction="tx", can_id=f"0x{self.txid:03X}",
                       data=frame.data.hex(" "), extended=False, remote=False)

    def _next(self, deadline: float) -> bytes:
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TransportTimeout("等待 CAN / ISO-TP 响应超时")
            frame = self.bus.recv(min(remaining, 0.02))
            if frame is None:
                continue
            self.log.event("can", direction="rx", can_id=f"0x{frame.arbitration_id:03X}",
                           data=frame.data.hex(" "), extended=frame.extended, remote=frame.remote)
            if frame.arbitration_id != self.rxid or frame.extended or frame.remote:
                continue
            if not 1 <= len(frame.data) <= 8:
                raise FlashError("ISO-TP 收到非法 DLC")
            return frame.data

    @staticmethod
    def separation(value: int) -> float:
        if 0 <= value <= 0x7F:
            return value / 1000.0
        if 0xF1 <= value <= 0xF9:
            return (value - 0xF0) / 10000.0
        raise FlashError(f"保留 STmin 编码 0x{value:02X}")

    def _flow_control(self):
        deadline, waits = time.monotonic() + self.timeout, 0
        while True:
            fc = self._next(deadline)
            if len(fc) < 3 or fc[0] >> 4 != 3:
                raise FlashError("发送分段 PDU 时期待 FC，却收到其他帧")
            status = fc[0] & 15
            if status == 0:
                return fc[1], self.separation(fc[2])
            if status == 1:
                waits += 1
                if waits > 3:
                    raise FlashError("FC WAIT 超过本工具限定的 3 次")
                deadline = time.monotonic() + self.timeout
            elif status == 2:
                raise FlashError("ECU 返回 FC Overflow")
            else:
                raise FlashError("非法 FC FlowStatus")

    def send(self, payload: bytes):
        """SF<=7；FF 先装6字节；CF 装7字节并遵守 ECU 的 BS/STmin。"""
        if not 1 <= len(payload) <= 4095:
            raise FlashError("本工具 ISO-TP PDU 长度限定为 1..4095")
        self.log.event("uds", direction="tx", data=payload.hex(" "))
        if len(payload) <= 7:
            self._send(bytes([len(payload)]) + payload)
            return
        self._send(bytes([0x10 | (len(payload) >> 8), len(payload) & 255]) + payload[:6])
        offset, sn, sent_in_block = 6, 1, 0
        bs, delay = self._flow_control()
        while offset < len(payload):
            # sleep 只保证不快于 ECU STmin；Windows 并非微秒级实时系统。
            if max(delay, self.tx_gap_s):
                time.sleep(max(delay, self.tx_gap_s))
            self._send(bytes([0x20 | sn]) + payload[offset:offset + 7])
            offset += 7
            sn, sent_in_block = (sn + 1) & 15, sent_in_block + 1
            if offset < len(payload) and bs and sent_in_block == bs:
                bs, delay = self._flow_control()
                sent_in_block = 0

    def receive(self, timeout: float) -> bytes:
        """第一帧等待按 P2/P2*；FF 后每个 CF 按 N_Cr 等待。"""
        first = self._next(time.monotonic() + timeout)
        kind = first[0] >> 4
        if kind == 0:
            size = first[0] & 15
            if not 1 <= size <= 7 or len(first) < size + 1:
                raise FlashError("非法 ISO-TP SF 长度")
            result = first[1:1 + size]
        elif kind == 1:
            if len(first) != 8:
                raise FlashError("经典 CAN FF 必须含 8 字节")
            size = ((first[0] & 15) << 8) | first[1]
            if not 8 <= size <= 4095:
                raise FlashError("非法/不支持的 ISO-TP FF 长度")
            result, sn, received_in_block = bytearray(first[2:]), 1, 0
            self._send(bytes([0x30, self.bs, self.stmin]))
            while len(result) < size:
                cf = self._next(time.monotonic() + self.timeout)
                if cf[0] != (0x20 | sn):
                    raise FlashError(f"CF 错序：期待 SN={sn}，实际 PCI=0x{cf[0]:02X}")
                needed = min(7, size - len(result))
                if len(cf) < needed + 1:
                    raise FlashError("非末帧 CF 太短或末帧不足")
                result.extend(cf[1:1 + needed])
                sn, received_in_block = (sn + 1) & 15, received_in_block + 1
                if len(result) < size and self.bs and received_in_block == self.bs:
                    self._send(bytes([0x30, self.bs, self.stmin]))
                    received_in_block = 0
            result = bytes(result)
        else:
            raise FlashError("期待响应的 SF/FF，却收到孤立 CF/FC")
        self.log.event("uds", direction="rx", data=result.hex(" "))
        return result


class UdsClient:
    def __init__(self, transport: IsoTp, log, host_p2=0.2, pending_limit=120.0):
        if host_p2 <= 0 or pending_limit <= 0:
            raise FlashError("UDS 超时必须为正数")
        self.tp, self.log = transport, log
        self.host_p2 = host_p2
        self.p2, self.p2star, self.pending_limit = host_p2, 5.0, pending_limit

    def request(self, data: bytes, max_wait_s=None, first_response_timeout_s=None) -> bytes:
        """@brief 发送一次请求，消费其全部 0x78，直到最终响应。
        @Pro 0x78 是继续等待，不是重发；设置总等待上限，避免坏 ECU 永远拖住 PC。
        P2 从请求分段发送结束开始计；写请求发生超时后绝不自动重试。
        max_wait_s 用于入口探测，把单次 0x78 等待压在入口剩余时间内。
        first_response_timeout_s 仅供旧版 Boot 擦除例程使用；其首次扇区擦除可能
        在首个 0x78 前阻塞数秒，不改变其他服务的 P2，也不重发擦除请求。
        """
        if max_wait_s is not None and max_wait_s <= 0:
            raise TransportTimeout("UDS 事务没有剩余等待时间")
        if first_response_timeout_s is not None and first_response_timeout_s <= 0:
            raise ValueError("首次响应等待时间必须为正数")
        overall = time.monotonic() + min(self.pending_limit, max_wait_s) if max_wait_s is not None else None
        self.tp.send(data)
        if overall is None:
            overall = time.monotonic() + self.pending_limit
        timeout = self.p2 if first_response_timeout_s is None else first_response_timeout_s
        while True:
            remaining = overall - time.monotonic()
            if remaining <= 0:
                raise TransportTimeout("UDS 事务超过总等待上限")
            response = self.tp.receive(min(timeout, remaining))
            if response[0] == 0x7F:
                if len(response) != 3 or response[1] != data[0]:
                    raise FlashError("否定响应格式或请求 SID 不匹配")
                if response[2] == 0x78:
                    self.log.event("pending", sid=f"0x{data[0]:02X}")
                    timeout = self.p2star
                    continue
                raise NegativeResponse(data[0], response[2])
            if response[0] != ((data[0] + 0x40) & 255):
                raise FlashError("肯定响应 SID 不匹配；停止，不能把旧响应当新操作成功")
            return response

    def enter(self, max_wait_s=None):
        response = self.request(b"\x10\x02", max_wait_s=max_wait_s)
        if len(response) != 6 or response[1] != 2:
            raise FlashError("编程会话响应格式不匹配")
        ecu_p2 = int.from_bytes(response[2:4], "big") / 1000
        ecu_p2star = int.from_bytes(response[4:6], "big") / 100
        if ecu_p2 <= 0 or ecu_p2star <= 0:
            raise FlashError("ECU 返回零会话时限")
        # PC 的调度容差不修改 ECU 的 P2 或 S3。
        self.p2, self.p2star = max(self.host_p2, ecu_p2), ecu_p2star + 0.2
        self.log.event("session", ecu_p2_s=ecu_p2, ecu_p2star_s=ecu_p2star,
                       host_p2_s=self.p2, host_p2star_s=self.p2star)

    def read_did(self, did: int, max_wait_s=None) -> bytes:
        echo = did.to_bytes(2, "big")
        response = self.request(b"\x22" + echo, max_wait_s=max_wait_s)
        if len(response) < 3 or response[1:3] != echo:
            raise FlashError("DID 响应回显错误")
        return response[3:]

    def identify(self, max_wait_s=None):
        identity = self.read_did(0xF180, max_wait_s=max_wait_s)
        if identity != BOOT_ID:
            raise FlashError(f"Boot ID {identity!r} 与本工具合同 {BOOT_ID!r} 不一致；拒绝擦除")
        return identity.decode("ascii")

    def keepalive(self):
        if self.request(b"\x3E\x00") != b"\x7E\x00":
            raise FlashError("TesterPresent 回显不匹配")

    def wait(self, seconds: float):
        """只在空闲事务之间等待并保活；不在 0x78 等待中插入其他请求。"""
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            time.sleep(min(0.5, max(0, deadline - time.monotonic())))
            self.keepalive()

    def unlock(self):
        """仅 NRC37 允许重新请求 seed；错误 key 不猜测、不暴力重试。"""
        for attempt in range(12):
            try:
                response = self.request(b"\x27\x01")
                break
            except NegativeResponse as error:
                if error.nrc != 0x37 or attempt == 11:
                    raise
                self.log.event("security_wait", retry=attempt + 1)
                self.wait(1.0)
        if len(response) != 6 or response[1] != 1:
            raise FlashError("Seed 响应必须为 67 01 加 4 字节")
        seed = int.from_bytes(response[2:], "big")
        if seed == 0:
            raise FlashError("意外的全零 seed；工具要求新建会话后显式解锁")
        key = development_key(seed).to_bytes(4, "big")
        if self.request(b"\x27\x02" + key) != b"\x67\x02":
            raise FlashError("Key 肯定响应不匹配")


class Programmer:
    """协议顺序编排；不包含 CAN 帧处理或 Flash 物理算法。"""
    def __init__(self, client: UdsClient, log, checkpoint=None, progress=None):
        self.client, self.log = client, log
        self.checkpoint = checkpoint or (lambda name: None)
        self.progress = progress or (lambda done, total, block: None)

    def stage(self, name):
        self.log.event("stage", name=name)
        self.checkpoint(name)

    def flash(self, image: Image, reset=True, step_each_block=False,
              stop_after_erase=False, stop_after_block=None, wrong_crc=False):
        self.stage("安全解锁前")
        self.client.unlock()
        self.stage("擦除 APP 与元数据前（破坏旧 APP）")
        # 已上板的旧 Boot 可能在首个 0x78 前阻塞约 7 秒；本请求单独容忍该时序。
        # 新 Boot 会先发送 0x78 再擦除，因此无需实际等待满 30 秒。
        response = self.client.request(b"\x31\x01\xFF\x00", first_response_timeout_s=30.0)
        if response != b"\x71\x01\xFF\x00":
            raise FlashError("擦除最终响应不匹配")
        self.stage("擦除完成；0x34 前")
        if stop_after_erase:
            return {"state": "intentional_stop_after_erase", "app_execution_verified": False}
        request = b"\x34\x00\x44" + APP_BASE.to_bytes(4, "big") + len(image.data).to_bytes(4, "big")
        response = self.client.request(request)
        if len(response) < 3 or response[1] & 15:
            raise FlashError("RequestDownload 长度格式非法")
        width = response[1] >> 4
        if not 1 <= width <= 8 or len(response) != 2 + width:
            raise FlashError("RequestDownload 最大块长编码非法")
        block_length = int.from_bytes(response[2:], "big")
        if not 3 <= block_length <= 256:
            raise FlashError("ECU 最大块长不符合项目限定 3..256")
        capacity, bsc, blocks = block_length - 2, 1, 0
        if stop_after_block is not None and not 1 <= stop_after_block <= (len(image.data) + capacity - 1) // capacity:
            raise FlashError("故障停止块号超过本次协商后的总块数；已擦除但不会继续写入或提交")
        self.log.event("download", address=f"0x{APP_BASE:08X}", size=len(image.data),
                       max_pdu=block_length, payload_per_block=capacity)
        for offset in range(0, len(image.data), capacity):
            if step_each_block or offset == 0:
                self.stage(f"发送 0x36 块 {blocks + 1} 前；BSC=0x{bsc:02X}")
            chunk = image.data[offset:offset + capacity]
            response = self.client.request(bytes([0x36, bsc]) + chunk)
            if response != bytes([0x76, bsc]):
                raise FlashError("TransferData BSC 回显不匹配")
            blocks += 1
            self.log.event("block", block=blocks, bsc=bsc, offset=offset, length=len(chunk))
            self.progress(offset + len(chunk), len(image.data), blocks)
            if stop_after_block == blocks:
                return {"state": "intentional_stop_after_block", "blocks": blocks,
                        "bytes": offset + len(chunk), "app_execution_verified": False}
            bsc = (bsc + 1) & 255  # 1..255 -> 0 -> 1；不是跳过 0。
        self.stage("全部字节已接收；0x37 校验及最终提交前")
        expected_crc = image.crc ^ (1 if wrong_crc else 0)
        response = self.client.request(b"\x37" + expected_crc.to_bytes(4, "big"))
        if len(response) != 5 or int.from_bytes(response[1:], "big") != image.crc:
            raise FlashError("ECU TransferExit 返回 CRC 与 BIN 不一致")
        status = self.client.read_did(0xF1A0)
        if (len(status) != 24 or status[0] != 6 or status[1] != 0
                or int.from_bytes(status[4:8], "big") != len(image.data)
                or int.from_bytes(status[8:12], "big") != len(image.data)
                or int.from_bytes(status[12:16], "big") != image.crc
                or int.from_bytes(status[16:20], "big") != 0):
            raise FlashError("F1A0 未确认 COMMITTED/OK/完整长度/CRC/无 Flash 错误")
        result = {"state": "committed", "bytes": len(image.data), "blocks": blocks,
                  "crc32": f"0x{image.crc:08X}", "reset_ack_received": False,
                  "app_execution_verified": False}
        self.stage("提交完成；复位前可通过 SWD 读回 Flash")
        if reset:
            if self.client.request(b"\x11\x01") != b"\x51\x01":
                raise FlashError("ECUReset 回显不匹配")
            result["reset_ack_received"] = True
            result["state"] = "committed_reset_ack"
            # 0x51 不是 APP 执行证明；复位后不能继续假装会话与解锁仍有效。
        return result
