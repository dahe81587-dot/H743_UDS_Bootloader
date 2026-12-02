"""仅用于PC软件验证的Python ECU模型，不执行实际C Boot代码、不接触硬件。

双方使用真实PC IsoTp实现交换CAN Frame，验证分段/流控/UDS编排；
因此不能排除双方共同实现错误，实际C主机回归和实板抓包仍不可缺少。
"""
import queue
import threading
import zlib

from flasher.core import (APP_BASE, BOOT_ID, FlashError, Frame, IsoTp,
                          TransportTimeout, development_key)


class Capture:
    def __init__(self):
        self.events = []

    def event(self, kind, **fields):
        self.events.append({"kind": kind, **fields})


class VirtualBus:
    def __init__(self):
        self.rx = queue.Queue()
        self.peer = None

    def send(self, frame: Frame):
        self.peer.rx.put(frame)

    def recv(self, timeout):
        try:
            return self.rx.get(timeout=max(timeout, 0.000001))
        except queue.Empty:
            return None


class SimulatedEcu:
    def __init__(self, log=None):
        self.pc, self.ecu = VirtualBus(), VirtualBus()
        self.pc.peer, self.ecu.peer = self.ecu, self.pc
        self.log = log or Capture()
        self.tp = IsoTp(self.ecu, self.log, 0x7E8, 0x7E0, stmin=0, timeout=0.2, tx_gap_s=0)
        self.stop = threading.Event()
        self.error = None
        self.requests, self.data, self.bsc_history = [], bytearray(), []
        self.programming, self.unlocked, self.erased, self.committed = False, False, False, False
        self.size, self.expected_bsc = 0, 1
        self.seed = 0x12345678
        self.status = bytes(24)
        self.thread = threading.Thread(target=self.run, daemon=True)

    def start(self):
        self.thread.start()
        return self

    def close(self):
        self.stop.set()
        self.thread.join(1)
        if self.thread.is_alive():
            raise AssertionError("模拟ECU线程未退出")
        if self.error:
            raise self.error

    def negative(self, sid, nrc):
        self.tp.send(bytes([0x7F, sid, nrc]))

    def run(self):
        try:
            while not self.stop.is_set():
                try:
                    request = self.tp.receive(0.05)
                except TransportTimeout:
                    continue
                self.requests.append(request)
                sid = request[0]
                if request == b"\x10\x02":
                    self.programming, self.unlocked = True, False
                    self.tp.send(b"\x50\x02\x00\x32\x01\xF4")
                elif request == b"\x22\xF1\x80":
                    self.tp.send(b"\x62\xF1\x80" + BOOT_ID)
                elif request == b"\x22\xF1\xA0":
                    self.tp.send(b"\x62\xF1\xA0" + self.status)
                elif request == b"\x3E\x00":
                    self.tp.send(b"\x7E\x00")
                elif request == b"\x27\x01" and self.programming:
                    self.tp.send(b"\x67\x01" + self.seed.to_bytes(4, "big"))
                elif request[:2] == b"\x27\x02":
                    if request[2:] != development_key(self.seed).to_bytes(4, "big"):
                        self.negative(sid, 0x35)
                    else:
                        self.unlocked = True
                        self.tp.send(b"\x67\x02")
                elif sid in (0x31, 0x34, 0x36, 0x37) and not self.unlocked:
                    self.negative(sid, 0x33)
                elif request == b"\x31\x01\xFF\x00":
                    self.data.clear()
                    self.erased, self.committed = True, False
                    self.tp.send(b"\x7F\x31\x78")
                    self.tp.send(b"\x7F\x31\x78")
                    self.tp.send(b"\x71\x01\xFF\x00")
                elif sid == 0x34:
                    if (len(request) != 11 or request[1:3] != b"\x00\x44"
                            or int.from_bytes(request[3:7], "big") != APP_BASE or not self.erased):
                        self.negative(sid, 0x31)
                    else:
                        self.size = int.from_bytes(request[7:], "big")
                        self.expected_bsc = 1
                        self.tp.send(b"\x74\x20\x01\x00")
                elif sid == 0x36:
                    if request[1] != self.expected_bsc or len(request) > 256:
                        self.negative(sid, 0x73)
                    else:
                        self.bsc_history.append(request[1])
                        self.expected_bsc = (self.expected_bsc + 1) & 255
                        self.data.extend(request[2:])
                        self.tp.send(b"\x76" + request[1:2])
                elif sid == 0x37:
                    crc = zlib.crc32(self.data) & 0xFFFFFFFF
                    if len(self.data) != self.size or request[1:] != crc.to_bytes(4, "big"):
                        self.negative(sid, 0x72)
                    else:
                        self.committed = True
                        self.status = (bytes([6, 0, 0, 0]) + self.size.to_bytes(4, "big") * 2
                                       + crc.to_bytes(4, "big") + bytes(4) + (1).to_bytes(4, "big"))
                        self.tp.send(b"\x77" + crc.to_bytes(4, "big"))
                elif request == b"\x11\x01" and self.committed:
                    self.tp.send(b"\x51\x01")
                    return
                else:
                    raise FlashError(f"模型未实现/异常请求 {request.hex()}")
        except Exception as error:
            self.error = error
