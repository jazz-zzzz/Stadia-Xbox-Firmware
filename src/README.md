# 固件源码

`bruce_pvt_xbox` 的完整可编译源码（支持在 Windows / Linux 上直接交叉编译）。

刷入步骤见上一级目录的 [README](../README.md)。

## 环境

Windows 或 Linux，Python 3.10 以上。

```bash
python3 -m venv .venv
. .venv/bin/activate
pip install -r requirements.txt
```

只有一个依赖 `ziglang`，它自带 Zig 编译器，不需要单独装 Zig。构建脚本调用 `python -m ziglang cc` 交叉编译。

## 输入

需要原厂量产镜像 `bruce_pvt_a_prod_signed.bin`（1,050,984 字节，SHA-256 `466ddd2dbcd8d1a66e2826f25849a6e5e45d9bb7e696e3fe0d500af56a5507a3`）。

本仓库里已经有一份，就在刷写工具目录下：

```
../StadiaController-main/stadiatool/data/bruce_pvt_a_prod_signed.bin
```

脚本会校验哈希，传错文件直接报错退出。

## 编译

```bash
python3 build.py ../StadiaController-main/stadiatool/data/bruce_pvt_a_prod_signed.bin
```

Windows 下可使用 `py -3 src/build.py StadiaController-main/stadiatool/data/bruce_pvt_a_prod_signed.bin`。产物路径也可以自己指定，加第二个参数即可：`build.py <base.bin> <out.bin>`。

## 单元测试（纯协议/状态机）

```bash
python -m ziglang cc -Wall -Wextra -Werror -Isrc src/stadia_xinput.c src/test_firmware.c -o src/.build/test_firmware
./src/.build/test_firmware
```

## 文件

| 文件 | 作用 |
|---|---|
| `build.py` | 构建脚本：交叉编译 + HOGP GATT 修复 + 函数跳转补丁 + 扩展 Flash 追加 |
| `bruce_direct.c` | 固件钩子主体：1000Hz XUSB / 原厂 HID 切换、BLE 收发、10ms 服务定时器、摇杆校准钩子 |
| `stadia_xinput.c` | 纯协议与状态机：XUSB 编码、`Assistant + X` 热键、BLE 震动时序、Xbox 360 LED 序列 |
| `stadia_xinput.h` | 报告布局、状态机结构、摇杆死区常量与公共声明 |
| `bruce_direct.ld` | 连接脚本：`.payload` 位于原镜像尾部之后的 Flash 扩展区 `0x60141000`（上限 `0x8000` = 32 KB），段首为 9 项回调表 |
| `series_report_map.h` | 283 字节 Xbox Series HID 报告映射 |
| `test_firmware.c` | 主机端 C 单元测试，验证编码、热键、BLE 震动状态机与 LED 序列逻辑 |
| `requirements.txt` | 依赖 |

`build.py` 将扩展代码追加在未改动签名的 `0x6013F000..0x60140968` 区域之后的 `0x60141000`（仍在 MPU 16 MB Flash XIP 与 Thumb `BL` ±16 MB 可达范围内），同时对所有原始字节与入口地址做了严格校验，不匹配即报错。

## 注意

产物的 HAB 签名是失效的（内容与长度被改过）。只有在已经烧掉 `FIELD_RETURN` eFuse 的手柄上才能启动，否则刷进去也开不了机。
