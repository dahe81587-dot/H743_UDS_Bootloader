"""原厂 ControlCAN legacy API 的 USBCAN2 适配；不冒用 CANalyst 或 zlgcan handle API。"""
from __future__ import annotations

import ctypes as C
import os
import struct
import time
from pathlib import Path

from .core import FlashError, Frame

U8, U16, U32 = C.c_uint8, C.c_uint16, C.c_uint32


class CanObject(C.Structure):
    _fields_ = [("ID", U32), ("TimeStamp", U32), ("TimeFlag", U8),
                ("SendType", U8), ("RemoteFlag", U8), ("ExternFlag", U8),
                ("DataLen", U8), ("Data", U8 * 8), ("Reserved", U8 * 3)]


class InitConfig(C.Structure):
    _fields_ = [("AccCode", U32), ("AccMask", U32), ("Reserved", U32),
                ("Filter", U8), ("Timing0", U8), ("Timing1", U8), ("Mode", U8)]


class BoardInfo(C.Structure):
    _fields_ = [("hw_Version", U16), ("fw_Version", U16), ("dr_Version", U16),
                ("in_Version", U16), ("irq_Num", U16), ("can_Num", U8),
                ("str_Serial_Num", U8 * 20), ("str_hw_Type", U8 * 40),
                ("Reserved", U16 * 4)]


class ErrorInfo(C.Structure):
    _fields_ = [("ErrCode", U32), ("Passive_ErrData", U8 * 3), ("ArLost_ErrData", U8)]


def dll_bits(path: Path) -> int:
    """@brief 不执行 DLL，先从 PE 头检查架构，避免令人困惑的 WinError193。"""
    with path.open("rb") as file:
        if file.read(2) != b"MZ":
            raise FlashError("指定文件不是 Windows PE DLL")
        file.seek(0x3C)
        offset = file.read(4)
        if len(offset) != 4:
            raise FlashError("DLL 的 DOS 头不完整")
        file.seek(struct.unpack("<I", offset)[0])
        header = file.read(6)
    if len(header) != 6 or header[:4] != b"PE\0\0":
        raise FlashError("DLL 的 PE 头无效")
    machine = struct.unpack("<H", header[4:])[0]
    if machine not in (0x14C, 0x8664):
        raise FlashError(f"仅支持 x86/x64 DLL，当前 machine=0x{machine:04X}")
    return 32 if machine == 0x14C else 64


class ZlgBus:
    def __init__(self, dll: Path, device_type=4, device_index=0, channel=0,
                 timing0=0x00, timing1=0x1C, listen_only=False):
        if os.name != "nt":
            raise FlashError("ControlCAN 真实设备模式仅支持 Windows")
        if not (device_type == 4 and device_index >= 0 and channel in (0, 1)):
            raise FlashError("当前适配只允许 legacy VCI_USBCAN2=4，通道0或1；其他型号不能猜测兼容")
        self.device, self.index, self.channel = device_type, device_index, channel
        self.opened, self.started = False, False
        self.pending = []
        self.dll_path = dll.resolve()
        bits = dll_bits(self.dll_path)
        if bits != C.sizeof(C.c_void_p) * 8:
            raise FlashError(f"DLL 是 {bits} 位，Python 是 {C.sizeof(C.c_void_p) * 8} 位；需要同位数 Python")
        if (C.sizeof(CanObject), C.sizeof(InitConfig), C.sizeof(BoardInfo), C.sizeof(ErrorInfo)) != (24, 16, 80, 8):
            raise FlashError("ctypes ABI 大小不符合原厂 ControlCAN 结构合同")
        # 保留目录句柄，依赖 DLL 与 ControlCAN.dll 放在同一原厂解压目录。
        self.directory = os.add_dll_directory(str(self.dll_path.parent))
        try:
            self.api = C.WinDLL(str(self.dll_path))
            self._bind()
        except (OSError, AttributeError) as error:
            self.directory.close()
            if isinstance(error, OSError) and getattr(error, "winerror", None) == 14001:
                raise FlashError("原厂 ControlCAN.dll 需要 Microsoft Visual C++ 2008 SP1 x64 MFC 运行库；"
                                 "当前系统并行程序集未就绪。请安装微软官方 x64 Redistributable 后重试 doctor") from error
            raise FlashError(f"加载原厂接口失败：{error}；检查依赖DLL、位数及是否为 legacy ControlCAN") from error
        self.config = InitConfig(0, 0xFFFFFFFF, 0, 1, timing0, timing1, int(listen_only))

    def _bind(self):
        """显式使用 Windows 固定宽度整数和 stdcall，避免指针截断/ABI 内存破坏。"""
        signatures = {
            "VCI_OpenDevice": [U32, U32, U32], "VCI_CloseDevice": [U32, U32],
            "VCI_InitCAN": [U32, U32, U32, C.POINTER(InitConfig)],
            "VCI_StartCAN": [U32, U32, U32], "VCI_ResetCAN": [U32, U32, U32],
            "VCI_ClearBuffer": [U32, U32, U32],
            "VCI_ReadBoardInfo": [U32, U32, C.POINTER(BoardInfo)],
            "VCI_ReadErrInfo": [U32, U32, U32, C.POINTER(ErrorInfo)],
            "VCI_Transmit": [U32, U32, U32, C.POINTER(CanObject), U32],
            "VCI_Receive": [U32, U32, U32, C.POINTER(CanObject), U32, C.c_int32],
        }
        for name, arguments in signatures.items():
            function = getattr(self.api, name)
            function.argtypes, function.restype = arguments, U32

    def _error(self, operation):
        info = ErrorInfo()
        ok = self.api.VCI_ReadErrInfo(self.device, self.index, self.channel, C.byref(info))
        detail = f"ErrCode=0x{info.ErrCode:08X}" if ok == 1 else "ErrInfo不可读"
        return FlashError(f"{operation} 失败（{detail}）；检查驱动、独占占用、接线/终端与波特率")

    def open(self):
        if self.api.VCI_OpenDevice(self.device, self.index, 0) != 1:
            raise FlashError("VCI_OpenDevice失败；确认USBCAN2原厂驱动、设备索引，关闭ZCANPRO/CANtest占用")
        self.opened = True
        try:
            info = BoardInfo()
            if self.api.VCI_ReadBoardInfo(self.device, self.index, C.byref(info)) != 1:
                raise self._error("VCI_ReadBoardInfo")
            if self.channel >= info.can_Num:
                raise FlashError(f"设备仅报告 {info.can_Num} 个通道，选择的通道不存在")
            self.info = {"hardware": bytes(info.str_hw_Type).split(b"\0")[0].decode("ascii", "replace"),
                         "serial": bytes(info.str_Serial_Num).split(b"\0")[0].decode("ascii", "replace"),
                         "channels": info.can_Num, "firmware": f"0x{info.fw_Version:04X}"}
            if self.api.VCI_InitCAN(self.device, self.index, self.channel, C.byref(self.config)) != 1:
                raise self._error("VCI_InitCAN")
            if self.api.VCI_ClearBuffer(self.device, self.index, self.channel) != 1:
                raise self._error("VCI_ClearBuffer")
            if self.api.VCI_StartCAN(self.device, self.index, self.channel) != 1:
                raise self._error("VCI_StartCAN")
            self.started = True
        except Exception:
            self.close()
            raise
        return self.info

    def send(self, frame: Frame):
        if not self.started or self.config.Mode != 0:
            raise FlashError("CAN 未启动或处于只听模式，不能发送")
        if not (0 <= frame.arbitration_id <= 0x7FF and 1 <= len(frame.data) <= 8
                and not frame.extended and not frame.remote):
            raise FlashError("发送限定标准数据帧，DLC1..8")
        obj = CanObject()
        obj.ID, obj.DataLen, obj.SendType = frame.arbitration_id, len(frame.data), 0
        obj.Data[:len(frame.data)] = frame.data
        if self.api.VCI_Transmit(self.device, self.index, self.channel, C.byref(obj), 1) != 1:
            raise self._error("VCI_Transmit")
        # 返回1只代表驱动接管；ECU操作成功必须由 UDS 肯定响应证明。

    def recv(self, timeout):
        deadline = time.monotonic() + timeout
        while True:
            if self.pending:
                return self.pending.pop(0)
            objects = (CanObject * 64)()
            count = self.api.VCI_Receive(self.device, self.index, self.channel, objects, 64, 0)
            if count == 0xFFFFFFFF or count > 64:
                raise self._error("VCI_Receive")
            for obj in objects[:count]:
                if obj.DataLen > 8:
                    raise FlashError("原厂驱动返回非法 DLC")
                self.pending.append(Frame(obj.ID, bytes(obj.Data[:obj.DataLen]),
                                          bool(obj.ExternFlag), bool(obj.RemoteFlag)))
            if self.pending:
                continue
            if time.monotonic() >= deadline:
                return None
            time.sleep(min(0.001, max(0, deadline - time.monotonic())))

    def close(self):
        if self.started:
            self.api.VCI_ResetCAN(self.device, self.index, self.channel)
            self.started = False
        if self.opened:
            self.api.VCI_CloseDevice(self.device, self.index)
            self.opened = False
        self.directory.close()
