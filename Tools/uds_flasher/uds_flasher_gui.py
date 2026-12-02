"""H743 UDS 刷写基本界面：内置原厂 DLL，选择 BIN 后检测或刷写。"""
from __future__ import annotations

import os
import queue
import re
import subprocess
import sys
import threading
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk
from tkinter.scrolledtext import ScrolledText

from flasher.core import FlashError, Image
from flasher.gui_workflow import BUNDLED_DLL, build_command, default_records_dir, inspect_adapter, inspect_selection, save_channel_config

ROOT = Path(sys.executable).resolve().parent if getattr(sys, "frozen", False) else Path(__file__).resolve().parent
RECORDS = default_records_dir()
PROGRESS = re.compile(r"0x36：(?P<done>\d+)/(?P<total>\d+)字节")


class FlasherWindow:
    """主线程只操作 Tk；工作线程独占 CLI 子进程和 CAN，事件经队列返回。"""

    def __init__(self, window: tk.Tk):
        """@brief 初始化窗口状态与异步事件队列。
        @Pro Tk 只能由主线程更新，CAN/CLI 工作线程因此只向队列投递结果。
        1. 初始化输入和进度变量；2. 创建界面；3. 注册关闭处理和周期事件消费。
        @param window 已创建的 Tk 根窗口。
        @return 无返回值。
        """
        self.window = window
        self.window.title("H743 APP 刷写")
        self.window.geometry("780x650")
        self.window.minsize(700, 560)
        self.events = queue.Queue()
        self.busy = False
        self.image = None
        self.dll = None
        self.mode = None
        self.image_path = tk.StringVar(value="尚未选择 APP BIN")
        self.dll_path = tk.StringVar(value="内置原厂 DLL 尚未找到")
        self.channel = tk.StringVar(value="0")
        self.entry_wait = tk.StringVar(value="30")
        self.no_reset = tk.BooleanVar(value=False)
        self.leave_in_boot = False
        self.image_info = tk.StringVar(value="选择镜像后显示大小、地址和 CRC")
        self.dll_info = tk.StringVar(value="")
        self.status = tk.StringVar(value="就绪：选择 APP BIN")
        self._use_bundled_dll()
        self.record = tk.StringVar(value="记录：启动操作后生成")
        self._layout()
        self.window.protocol("WM_DELETE_WINDOW", self._close)
        self.window.after(100, self._drain_events)

    def _layout(self):
        """@brief 绘制基本操作和默认收起的高级设置。
        @Pro 把破坏性“开始刷写”与只读选文件明确分开，降低误操作。
        1. 绘制文件和通道选择；2. 绘制检测/刷写按钮；3. 绘制状态和记录区。
        @return 无返回值。
        """
        body = ttk.Frame(self.window, padding=16)
        body.pack(fill="both", expand=True)
        ttk.Label(body, text="APP 刷写", font=("Microsoft YaHei UI", 18, "bold")).pack(anchor="w")
        ttk.Label(body, text="选择 APP 的 .bin；点击“开始刷写”后自动切换 Boot、下载并请求重启。",
                  wraplength=700).pack(anchor="w", pady=(3, 14))

        files = ttk.LabelFrame(body, text="1  文件与通道", padding=10)
        files.pack(fill="x")
        files.columnconfigure(1, weight=1)
        ttk.Button(files, text="选择 APP BIN", command=self._choose_image).grid(row=0, column=0, sticky="w", padx=(0, 8))
        ttk.Label(files, textvariable=self.image_path, wraplength=540).grid(row=0, column=1, sticky="w")
        ttk.Label(files, textvariable=self.image_info, foreground="#555555").grid(row=1, column=1, sticky="w", pady=(0, 8))
        ttk.Button(files, text="更换 DLL", command=self._choose_dll).grid(row=2, column=0, sticky="w", padx=(0, 8))
        ttk.Label(files, textvariable=self.dll_path, wraplength=540).grid(row=2, column=1, sticky="w")
        ttk.Label(files, textvariable=self.dll_info, foreground="#555555").grid(row=3, column=1, sticky="w", pady=(0, 8))
        channel_line = ttk.Frame(files)
        channel_line.grid(row=4, column=1, sticky="w")
        ttk.Label(channel_line, text="USBCAN2 通道：").pack(side="left")
        self.channel_box = ttk.Combobox(channel_line, textvariable=self.channel, values=("0", "1"),
                                        width=4, state="readonly")
        self.channel_box.pack(side="left")
        ttk.Label(channel_line, text="  500 kbit/s · 物理 ID 0x7E0 / 0x7E8 · 设备索引 0").pack(side="left")

        actions = ttk.LabelFrame(body, text="2  操作", padding=10)
        actions.pack(fill="x", pady=12)
        self.probe_button = ttk.Button(actions, text="检测 Boot（可能切换运行中的 APP）", command=lambda: self._start("probe"))
        self.probe_button.pack(side="left")
        self.flash_button = ttk.Button(actions, text="开始刷写（擦除旧 APP）", command=lambda: self._start("flash"))
        self.flash_button.pack(side="left", padx=10)
        ttk.Label(actions, text="选文件不会自动发送或擦除", foreground="#555555").pack(side="left")

        self.advanced_toggle = ttk.Button(body, text="高级设置 ▸", command=self._toggle_advanced)
        self.advanced_toggle.pack(anchor="w")
        self.advanced = ttk.Frame(body)
        ttk.Label(self.advanced, text="等待 Boot：").pack(side="left")
        self.wait_box = ttk.Combobox(self.advanced, textvariable=self.entry_wait,
                                     values=("10", "30", "60"), width=4, state="readonly")
        self.wait_box.pack(side="left")
        ttk.Label(self.advanced, text=" 秒    ").pack(side="left")
        self.no_reset_box = ttk.Checkbutton(self.advanced, text="提交后留在 Boot（用于 SWD 读回）",
                                            variable=self.no_reset)
        self.no_reset_box.pack(side="left")
        self.doctor_button = ttk.Button(self.advanced, text="检查 DLL/运行库（不打开设备）",
                                         command=lambda: self._start("doctor"))
        self.doctor_button.pack(side="left", padx=(12, 0))
        self.device_button = ttk.Button(self.advanced, text="检测适配器（不发 CAN）",
                                         command=lambda: self._start("list-device"))
        self.device_button.pack(side="left", padx=(8, 0))

        ttk.Label(body, textvariable=self.status, wraplength=700).pack(anchor="w")
        self.progress = ttk.Progressbar(body, mode="determinate", maximum=100)
        self.progress.pack(fill="x", pady=(8, 4))
        ttk.Label(body, textvariable=self.record, wraplength=700, foreground="#555555").pack(anchor="w")
        ttk.Label(body, text="过程与结果").pack(anchor="w", pady=(10, 3))
        self.output = ScrolledText(body, height=9, state="disabled", wrap="word", font=("Consolas", 10))
        self.output.pack(fill="both", expand=True)
        ttk.Label(body, text="当前 AppDemo 的升级许可、输出安全、NVM 默认关闭；未接入实际信号时自动切换会被拒绝。",
                  foreground="#805000", wraplength=700).pack(anchor="w", pady=(8, 0))

    def _toggle_advanced(self):
        """@brief 展开或收起高级设置。
        @Pro 常规操作保持界面简洁；台架需要时才显示等待和留在 Boot 选项。
        1. 检查当前布局；2. 隐藏或显示选项；3. 更新按钮文案。
        @return 无返回值。
        """
        if self.advanced.winfo_manager():
            self.advanced.pack_forget()
            self.advanced_toggle.configure(text="高级设置 ▸")
        else:
            self.advanced.pack(after=self.advanced_toggle, anchor="w", pady=(0, 8))
            self.advanced_toggle.configure(text="高级设置 ▾")

    def _append(self, line):
        """@brief 向只读过程区追加一行。
        @Pro 只在 Tk 主线程调用，避免工作线程跨线程修改控件。
        1. 临时允许写入；2. 追加并滚动；3. 恢复只读。
        @param line 一行 CLI 输出或 GUI 提示。
        @return 无返回值。
        """
        self.output.configure(state="normal")
        self.output.insert("end", line + "\n")
        self.output.see("end")
        self.output.configure(state="disabled")

    def _choose_image(self):
        """@brief 选择并离线检查 APP BIN。
        @Pro 选文件不能启动刷写；先检查向量、范围和 CRC 并展示摘要。
        1. 弹出文件对话框；2. 使用既有 Image.load 检查；3. 保存或清除选择状态。
        @return 无返回值。
        """
        chosen = filedialog.askopenfilename(title="选择 APP 原始 BIN", filetypes=[("APP BIN", "*.bin")])
        if not chosen:
            return
        try:
            self.image = Image.load(Path(chosen))
        except (FlashError, OSError) as error:
            self.image = None
            self.image_path.set("尚未选择有效 APP BIN")
            self.image_info.set(str(error))
            messagebox.showerror("镜像检查失败", str(error))
            return
        self.image_path.set(str(self.image.path))
        self.image_info.set(f"{len(self.image.data)} 字节 · 地址 0x08020000 · CRC32 0x{self.image.crc:08X}")

    def _choose_dll(self):
        """@brief 选择原厂 DLL 并只读检查位数。
        @Pro DLL 加载留到操作者明确开始操作；选文件时只检查 PE 头。
        1. 弹出文件对话框；2. 检查 PE 与 Python 位数；3. 保存或清除选择状态。
        @return 无返回值。
        """
        chosen = filedialog.askopenfilename(title="选择原厂 ControlCAN.dll", filetypes=[("DLL 文件", "*.dll")])
        if not chosen:
            return
        candidate = Path(chosen)
        try:
            bits = inspect_adapter(candidate)
        except (FlashError, OSError) as error:
            self.dll = None
            self.dll_path.set("尚未选择有效 ControlCAN.dll")
            self.dll_info.set(str(error))
            messagebox.showerror("DLL 检查失败", str(error))
            return
        self.dll = candidate.resolve()
        self.dll_path.set(str(self.dll))
        self.dll_info.set(f"{bits} 位 PE 文件 · 真实驱动和设备将在开始操作后检查")

    def _use_bundled_dll(self):
        """启动时离线检查随工具提供的原厂 DLL，不打开设备。"""
        try:
            bits = inspect_adapter(BUNDLED_DLL)
        except (FlashError, OSError) as error:
            self.dll_info.set(f"内置 DLL 不可用：{error}；可点击“更换 DLL”")
            return
        self.dll = BUNDLED_DLL.resolve()
        self.dll_path.set(f"内置原厂 ControlCAN.dll（{bits} 位）")
        self.dll_info.set("无需选择 DLL；真实驱动和设备将在开始操作后检查")

    def _start(self, mode):
        """@brief 在明确点击后预检并启动一次 CLI 操作。
        @Pro 不让选文件触发 ECU 写入；启动前重读镜像并比对 SHA-256，避免误用变更文件。
        1. 检查输入和模式；2. 创建配置快照及参数；3. 锁定控件并启动工作线程。
        @param mode doctor、list-device、probe 或 flash。
        @return 无返回值；失败时仅弹错，不打开 CAN。
        """
        if self.busy:
            return
        try:
            if self.dll is None:
                raise FlashError("内置 ControlCAN.dll 不可用；请检查工具文件或更换 DLL")
            if mode == "flash" and self.image is None:
                raise FlashError("请先选择 APP .bin")
            # 开始前重新读取文件，防止选择后被外部程序替换。
            if mode == "flash":
                checked_image, _ = inspect_selection(self.image.path, self.dll)
                if checked_image.sha256 != self.image.sha256:
                    raise FlashError("APP BIN 在选择后发生变化；请重新选择并检查")
            else:
                inspect_adapter(self.dll)
                checked_image = None
            config = save_channel_config(int(self.channel.get()), RECORDS)
            self.leave_in_boot = mode == "flash" and self.no_reset.get()
            command = build_command(mode, checked_image, self.dll, config, RECORDS,
                                    int(self.entry_wait.get()), self.leave_in_boot)
        except (FlashError, OSError, ValueError) as error:
            messagebox.showerror("无法开始", str(error))
            return
        self.mode = mode
        self.busy = True
        self.progress["value"] = 0
        self.status.set({"doctor": "正在检查 DLL 和运行库…", "list-device": "正在检测 USBCAN2 适配器…",
                         "probe": "正在检测 Boot 身份…", "flash": "正在请求进入 Boot…"}[mode])
        self.record.set("记录：环境检查不生成运行记录" if mode == "doctor" else "记录：等待 CLI 创建")
        self.probe_button.configure(state="disabled")
        self.flash_button.configure(state="disabled")
        self.doctor_button.configure(state="disabled")
        self.device_button.configure(state="disabled")
        self.channel_box.configure(state="disabled")
        self.wait_box.configure(state="disabled")
        self.no_reset_box.configure(state="disabled")
        self.advanced_toggle.configure(state="disabled")
        self._append({"doctor": "检查 DLL 和运行库；不会打开 CAN 设备。",
                      "list-device": "打开 USBCAN2 并读取板卡信息；不会发送 CAN 帧。",
                      "probe": "开始检测 Boot；可能请求运行中的 APP 安全复位。",
                      "flash": "开始刷写；将擦除旧 APP，随后完整下载、校验并请求复位。"}[mode])
        threading.Thread(target=self._run_cli, args=(command,), daemon=True).start()

    def _run_cli(self, command):
        """@brief 在工作线程执行唯一 CLI 刷写入口。
        @Pro GUI 不并行接收 CAN 或实现第二套协议，保留 CLI 的独占事务和错误记录。
        1. 启动无 shell 子进程并合并输出；2. 逐行投递主线程；3. 投递退出码或启动错误。
        @param command 已校验的子进程参数列表。
        @return 无返回值。
        """
        try:
            flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
            process = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.DEVNULL,
                                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                       text=True, encoding="utf-8", errors="replace", bufsize=1,
                                       creationflags=flags)
            assert process.stdout is not None
            for line in process.stdout:
                self.events.put(("line", line.rstrip("\r\n")))
            self.events.put(("done", process.wait()))
        except (OSError, ValueError) as error:
            self.events.put(("error", str(error)))

    def _drain_events(self):
        """@brief 在 Tk 主线程消费 CLI 输出并更新状态。
        @Pro CLI 已经提供阶段、下载字节数和记录路径；界面只解析展示，不改写刷写结论。
        1. 取尽已到达事件；2. 显示文本、进度或结束状态；3. 安排下一次轮询。
        @return 无返回值。
        """
        try:
            while True:
                kind, value = self.events.get_nowait()
                if kind == "line":
                    self._append(value)
                    if value.startswith("验证记录："):
                        self.record.set("记录：" + value.split("：", 1)[1])
                    elif "Boot身份：" in value:
                        self.status.set("已确认 Boot 身份" if self.mode == "probe" else "已确认 Boot 身份，正在刷写…")
                    elif "擦除 APP" in value:
                        self.status.set("准备擦除旧 APP…")
                    elif "提交完成" in value:
                        self.status.set("镜像已提交，正在请求 ECU 复位…")
                    match = PROGRESS.search(value)
                    if match:
                        done, total = int(match["done"]), int(match["total"])
                        if total:
                            self.progress["value"] = min(100, round(100 * done / total))
                            self.status.set(f"正在下载 APP：{done}/{total} 字节")
                elif kind == "done":
                    self._finish(value == 0)
                elif kind == "error":
                    self._append("启动失败：" + value)
                    self._finish(False)
        except queue.Empty:
            pass
        self.window.after(100, self._drain_events)

    def _finish(self, success):
        """@brief 显示最终结果并恢复按钮。
        @Pro CLI 退出码决定操作成功与否；0x51 只能证明收到复位肯定响应。
        1. 解锁界面；2. 按模式及留在 Boot 设置显示结论；3. 失败时提示恢复路径。
        @param success CLI 是否以零退出码结束。
        @return 无返回值。
        """
        self.busy = False
        self.probe_button.configure(state="normal")
        self.flash_button.configure(state="normal")
        self.doctor_button.configure(state="normal")
        self.device_button.configure(state="normal")
        self.channel_box.configure(state="readonly")
        self.wait_box.configure(state="readonly")
        self.no_reset_box.configure(state="normal")
        self.advanced_toggle.configure(state="normal")
        if success and self.mode == "flash":
            self.progress["value"] = 100
            if self.leave_in_boot:
                self.status.set("镜像已提交；按所选设置留在 Boot，APP 尚未启动")
            else:
                self.status.set("刷写提交并收到复位肯定响应；APP 实际启动仍需实板确认")
        elif success and self.mode == "doctor":
            self.status.set("DLL 与运行库检查通过；未打开 CAN 设备")
        elif success and self.mode == "list-device":
            self.status.set("USBCAN2 适配器检测通过；未向 ECU 发送 CAN 帧")
        elif success:
            self.status.set("Boot 身份检测完成；没有擦除 Flash")
        elif self.mode == "doctor":
            self.status.set("环境检查失败；检查原厂 DLL 和微软运行库")
        elif self.mode == "list-device":
            self.status.set("适配器检测失败；检查驱动、USB 连接和设备占用")
        elif self.mode == "probe":
            self.status.set("Boot 检测失败；未擦除 Flash，请检查 ECU 供电、CAN 接线和通道")
        else:
            self.status.set("操作失败；查看下方错误与记录。若已擦除，需重新完整刷写")

    def _close(self):
        """@brief 处理关闭窗口动作。
        @Pro 刷写中误关窗口会中断进程并可能留下无效 APP，因此操作中拒绝正常关闭。
        1. 检查是否忙碌；2. 忙碌时提示等待；3. 空闲时销毁窗口。
        @return 无返回值。
        """
        if self.busy:
            messagebox.showwarning("刷写进行中", "请等待操作结果。强制结束进程可能使旧 APP 不可启动。")
            return
        self.window.destroy()


def main():
    """@brief 启动简易刷写界面。
    @Pro GUI 是 CLI 的操作外壳；Tk 主循环不直接调用 CAN 接口。
    1. 创建根窗口；2. 建立界面对象；3. 进入 Tk 事件循环。
    @return 窗口关闭后返回。
    """
    window = tk.Tk()
    if "--self-test" in sys.argv[1:]:
        window.withdraw()
        app = FlasherWindow(window)
        try:
            if app.dll is None or not (ROOT / "config" / "usbcan2.json").is_file():
                raise FlashError("发行包缺少原厂 DLL 或协议配置")
            command = build_command("doctor", None, app.dll, ROOT / "config" / "usbcan2.json", RECORDS)
            flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
            check = subprocess.run(command, cwd=ROOT, stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   text=True, encoding="utf-8", errors="replace",
                                   creationflags=flags, timeout=20)
            if check.returncode != 0 or '"dll_exports_loaded": true' not in check.stdout:
                raise FlashError("GUI 无法调用刷写内核完成 DLL 环境检查：" + check.stdout[-500:])
            window.update_idletasks()
        finally:
            window.destroy()
        return
    FlasherWindow(window)
    window.mainloop()


if __name__ == "__main__":
    main()
