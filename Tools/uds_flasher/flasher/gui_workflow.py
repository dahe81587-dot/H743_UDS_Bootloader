"""GUI 基本模式的离线检查和命令构造；真实 CAN/UDS 仍由 CLI 唯一入口执行。"""
from __future__ import annotations

import ctypes
import json
import os
import sys
from datetime import datetime, timezone
from pathlib import Path

from flasher.core import FlashError, Image
from flasher.zlg import dll_bits

if getattr(sys, "frozen", False):
    executable_dir = Path(sys.executable).resolve().parent
    ROOT = executable_dir.parent if executable_dir.name.lower() == "cli" else executable_dir
else:
    ROOT = Path(__file__).resolve().parents[1]
BUNDLED_DLL = ROOT / "vendor" / "ControlCANx64" / "ControlCAN.dll"


def default_records_dir() -> Path:
    """@brief 取得可写的运行记录目录。
    @Pro 发行包可能放在只读目录，记录不能写到 EXE 或 PyInstaller 的临时解包区。
    1. 源码运行时沿用项目 records；2. 打包运行时选用户本地数据目录；3. 返回路径。
    @return 不创建目录的记录路径。
    """
    if not getattr(sys, "frozen", False):
        return ROOT / "records"
    base = Path(os.environ.get("LOCALAPPDATA") or Path.home())
    return base / "H743Flasher" / "records"


def inspect_selection(image_path: Path, dll_path: Path):
    """@brief 在真实 CAN 操作前检查选中的 APP 与 DLL。
    @Pro GUI 与 CLI 使用同一镜像检查函数，避免错误 BIN 进入刷写路径。
    1. 读取并检查 APP BIN；2. 检查 DLL PE 格式和位数；3. 返回快照供启动前比对。
    @param image_path 原始 APP BIN 路径。
    @param dll_path 原厂 ControlCAN.dll 路径。
    @return 镜像对象和 DLL 位数；失败时抛出异常，且不打开设备。
    """
    image = Image.load(image_path)
    bits = inspect_adapter(dll_path)
    return image, bits


def inspect_adapter(dll_path: Path) -> int:
    """@brief 只读检查 DLL 的 PE 类型和运行位数。
    @Pro 原厂 DLL 加载会执行其初始化代码，因此先用文件头判错，不加载 DLL。
    1. 检查扩展名；2. 读取 PE 位数；3. 与 Python 进程位数比较并返回。
    @param dll_path 待选原厂 DLL 路径。
    @return 匹配时返回 32 或 64；不匹配时抛出异常。
    """
    if dll_path.suffix.lower() != ".dll":
        raise FlashError("请选择原厂 ControlCAN.dll 文件")
    bits = dll_bits(dll_path)
    python_bits = ctypes.sizeof(ctypes.c_void_p) * 8
    if bits != python_bits:
        raise FlashError(f"DLL 为 {bits} 位，当前 Python 为 {python_bits} 位；请使用相同位数")
    return bits


def save_channel_config(channel: int, records_dir: Path) -> Path:
    """@brief 为本次 GUI 操作保存独立 CAN 配置。
    @Pro CLI 以配置文件为证据来源，GUI 改通道时应保存快照而不覆盖基准配置。
    1. 限定通道为 0/1；2. 读取基准配置并替换通道；3. 以独占创建保存快照。
    @param channel USBCAN2 通道 0 或 1。
    @param records_dir 记录目录。
    @return 本次新配置路径；失败时不调用 CLI。
    """
    if channel not in (0, 1):
        raise FlashError("USBCAN2 通道只能为 0 或 1")
    config = json.loads((ROOT / "config" / "usbcan2.json").read_text(encoding="utf-8-sig"))
    config["channel"] = channel
    folder = records_dir / "gui_config"
    folder.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S_%fZ")
    path = folder / f"usbcan2_{stamp}.json"
    with path.open("x", encoding="utf-8") as stream:
        json.dump(config, stream, ensure_ascii=False, indent=2)
        stream.write("\n")
    return path


def build_command(mode: str, image: Image | None, dll_path: Path,
                  config_path: Path, records_dir: Path,
                  entry_wait: int = 30, leave_in_boot: bool = False) -> list[str]:
    """@brief 构造 GUI 调用既有 CLI 的安全参数列表。
    @Pro 刷写协议只有 CLI 一份实现；参数列表避免路径空格被 shell 重新解释。
    1. 校验允许的模式和高级选项；2. 填入 Python、配置、DLL 和记录路径；
    3. 按模式加入镜像、入口期限与可选的留在 Boot 参数。
    @param mode 仅允许 doctor、list-device、probe 或正常 flash。
    @param image 已预检镜像；flash 时必填，其余模式可为空。
    @param dll_path 原厂 DLL 路径。
    @param config_path 本次配置快照路径。
    @param records_dir 本次 CLI 记录目录。
    @param entry_wait Boot 身份等待秒数，只能为 10/30/60。
    @param leave_in_boot 仅 flash 可选，跳过提交后的 ECUReset。
    @return 可直接传给 subprocess 的参数列表；无 shell 字符串。
    """
    if mode not in ("doctor", "list-device", "probe", "flash"):
        raise FlashError("GUI 只支持环境检查、适配器检测、Boot 检测和正常完整刷写")
    if mode == "flash" and image is None:
        raise FlashError("刷写前必须选择并检查 APP BIN")
    if entry_wait not in (10, 30, 60):
        raise FlashError("等待 Boot 时间只能选 10、30 或 60 秒")
    if mode != "flash" and leave_in_boot:
        raise FlashError("仅刷写可选择提交后留在 Boot")
    if getattr(sys, "frozen", False):
        cli = ROOT / "cli" / "H743FlasherCLI.exe"
        if not cli.is_file():
            raise FlashError("发行包缺少 H743FlasherCLI.exe；请重新解压完整文件夹")
        command = [str(cli)]
    else:
        command = [sys.executable, "-u", "-X", "utf8", "-B", str(ROOT / "uds_flasher.py")]
    command.extend(["--config", str(config_path), "--dll", str(dll_path.resolve()),
                    "--log-dir", str(records_dir), mode])
    if mode == "flash":
        command.append(str(image.path))
    if mode in ("probe", "flash"):
        command.extend(["--entry-wait", str(entry_wait)])
    if leave_in_boot:
        command.append("--no-reset")
    return command
