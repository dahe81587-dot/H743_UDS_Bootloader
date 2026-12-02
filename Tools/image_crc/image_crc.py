#!/usr/bin/env python3
"""计算 APP bin 文件的 CRC-32/ISO-HDLC，并生成 UDS 0x37 CRC 参数。

该工具只读取本地文件，不连接 CAN，也不是 PC 端刷写器。Python 的
``zlib.crc32`` 与本项目约定的 CRC-32/ISO-HDLC 参数一致。
"""

from __future__ import annotations

import argparse
import pathlib
import zlib


def calculate_crc32(data: bytes) -> int:
    """计算一段数据的 CRC-32/ISO-HDLC。

    @Pro UDS 0x37提交前，PC端必须用与ECU完全相同的参数计算原始bin文件CRC。本函数直接使用Python
    zlib实现标准CRC-32/ISO-HDLC，并限制为无符号32位结果；把算法封装成纯函数也便于用标准向量导入
    测试，而不需要启动命令行解析或连接CAN。

    1. 接收已经从镜像文件读取的原始字节；
    2. 调用 zlib.crc32 使用项目约定的 CRC-32/ISO-HDLC 参数计算；
    3. 用 0xFFFFFFFF 掩码统一为无符号 32 位结果；
    4. 返回 CRC，不修改输入数据。

    Args:
        data: 需要参与计算的原始字节。

    Returns:
        0..0xFFFFFFFF 范围内的无符号 CRC32。
    """

    # ``& 0xFFFFFFFF`` 消除不同 Python/zlib 版本对有符号显示的差异。
    return zlib.crc32(data) & 0xFFFFFFFF


def parse_arguments() -> argparse.Namespace:
    """解析命令行参数。

    @Pro 工具当前边界只是离线CRC计算，不应悄悄承担刷写或修改镜像。本函数只声明一个必需的只读bin
    路径参数，并把帮助文本集中在argparse中；文件是否存在和读取错误由后续标准路径接口明确报告。

    1. 创建命令行参数解析器并写明工具只计算 CRC；
    2. 注册唯一必需的 image 路径参数，并转换为 pathlib.Path；
    3. 解析当前命令行并返回命名空间。

    Returns:
        包含 ``image`` 路径的 argparse 命名空间。
    """

    parser = argparse.ArgumentParser(
        description="计算 UDS Bootloader APP 镜像 CRC32（不执行刷写）"
    )
    parser.add_argument("image", type=pathlib.Path, help="APP .bin 文件路径")
    return parser.parse_args()


def main() -> int:
    """读取镜像并输出长度、CRC 和 0x37 大端参数。

    @Pro 用户需要同时核对输入文件、有效长度、ECU比较用CRC以及0x37报文中的大端四字节。本函数读取
    完整bin，调用唯一CRC实现并输出上述四项信息；它不写文件、不修改镜像也不发送CAN，保持工具与刷写
    客户端边界清晰。

    1. 解析命令行，取得待检查 APP bin 路径；
    2. 以只读方式一次性读取镜像全部字节；
    3. 调用唯一 CRC 函数计算 ECU 期望值；
    4. 输出绝对路径、有效长度和十六进制 CRC；
    5. 把 CRC 转换为 0x37 使用的 4 字节大端参数并输出；
    6. 返回 0 表示离线计算成功。

    Returns:
        成功返回 0；文件读取错误由 Python 以非零状态报告。
    """

    arguments = parse_arguments()
    image_data = arguments.image.read_bytes()
    image_crc = calculate_crc32(image_data)

    print(f"image={arguments.image.resolve()}")
    print(f"size={len(image_data)}")
    print(f"crc32=0x{image_crc:08X}")
    print(f"uds_0x37_parameter={image_crc.to_bytes(4, 'big').hex(' ').upper()}")
    return 0


if __name__ == "__main__":
    # 只有直接运行脚本才进入 main；被测试代码导入时不会自动解析命令行。
    raise SystemExit(main())
