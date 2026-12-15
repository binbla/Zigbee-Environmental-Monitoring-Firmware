# ZEMS Firmware

ZEMS（Zigbee Environmental Monitoring System）是面向机房环境监测的 ESP32-H2 固件。它通过 I²C 读取 SHT4x 温湿度传感器，作为常在线 Zigbee End Device 接入 Zigbee2MQTT。每颗传感器对应一个应用端点，温度和湿度分别使用标准 ZCL 测量 Cluster。

## 硬件与软件

| 项目 | 配置 |
| --- | --- |
| 开发板 | Waveshare ESP32-H2-Zero，4 MB Flash |
| 固件工具链 | ESP-IDF **6.2.0**，目标 `esp32h2` |
| 托管组件 | ESP Zigbee SDK **2.1.1**、LED Strip **3.0.3**，见 [dependencies.lock](dependencies.lock) |
| 传感器 | SHT40，驱动候选地址 `0x44`、`0x45`、`0x46`，以模块实际地址为准 |
| 接收端 | 已使用 ZBM-MG24（EmberZNet 7.4.5.0）、Zigbee2MQTT 2.14.4 和 Mosquitto 联调 |
| Zigbee 设备信息 | 厂商 `ZEMS`，型号 `ZEMS-ZED` |

## 接线

| 传感器引脚 | 接 Bus 0 时 | 接 Bus 1 时 |
| --- | --- | --- |
| SDA | GPIO0 | GPIO4 |
| SCL | GPIO1 | GPIO5 |
| VDD | 3V3 | 3V3 |
| GND | GND | GND |

断电后接线。两条总线各以 100 kHz 运行，SDA 和 SCL 分别上拉至 3.3 V，短线可使用 4.7 kΩ。模块已带上拉时可以直接使用。不同总线上允许同一个 I²C 地址，同一条总线上的设备地址须唯一。

## 构建与烧录

激活 ESP-IDF 6.2.0 后，在本目录执行。按实际情况替换 `/dev/ttyACM0`。首次构建会获取锁文件指定的托管组件。

```sh
idf.py set-target esp32h2
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

构建生成 `build/zems_firmware.bin`。使用板载 Type-C 可供电、烧录和读日志。需要打开监控而不触发复位时，运行 `idf.py -p /dev/ttyACM0 monitor --no-reset --timestamps`。按 **Ctrl+]** 退出监控。

普通烧录和 RESET 会保留 NVS 配网信息。默认 USB 构建在上电或外部 RESET 后等待约 500 ms，再执行一次软件重启，以改善实板上偶发的 USB 日志无输出。因此串口在硬件复位后可能显示 `Reset reason: software`。

## 加入 Zigbee2MQTT

1. 将 [zems-zed.mjs](zigbee2mqtt/zems-zed.mjs) 放入 Zigbee2MQTT 数据目录的 `external_converters/`。在现有配置的 `advanced` 下启用以下选项，然后重启 Zigbee2MQTT。

   ```yaml
   advanced:
     enable_external_js: true
   ```

2. 首次配网时在 Zigbee2MQTT 短时开启 **Permit Join**。设备上电后扫描并加入，串口显示 `Joined network`，接收端应完成 Interview。
3. 已入网的设备更新转换器后，在 Zigbee2MQTT 执行 **Reconfigure**，为每个测量端点绑定 Cluster 并配置上报。拓扑变化后，先 **Interview** 再 **Reconfigure**。
4. 订阅默认前缀下的 `zigbee2mqtt/<friendly_name>`，确认收到测量值。按 RESET 复测时，在 Zigbee2MQTT 保留该设备，用关闭 Permit Join 的条件验证 `Restored network` 和后续上报。

## 端点与测量数据

启动时按总线发现受支持的传感器，并使用 `(bus_id << 5) + device_index + 1` 分配端点。Bus 0 第一颗设备为 **EP1**，Bus 1 第一颗为 **EP33**。端点拓扑在本次运行中固定。新增设备可以先在串口看到采样，设备重启后才会参与 Zigbee 端点分配。

| 测量 | ZCL Cluster | `measuredValue` | MQTT 字段示例 |
| --- | --- | --- | --- |
| 温度 | `0x0402` | 有符号整数，单位 0.01 °C | `temperature_ep1` |
| 相对湿度 | `0x0405` | 无符号整数，单位 0.01% RH | `humidity_ep1` |

固件约每 **2 秒**采样，约每 **30 秒**重新发现 I²C 设备。Zigbee 属性每 **1 秒**刷新，转换器将上报间隔配置为 **3 秒**。CRC 错误、通信错误或样本过期时，相应属性读回 `null`，固件暂停该测量项的上报。MQTT 状态可能仍保留上一次有效值。验收时以新的 `attributeReport` 或 MQTT 消息为准。[SHT4x 数据手册](https://sensirion.com/media/documents/33FD6951/662A593A/HT_DS_Datasheet_SHT4x.pdf)

## 按键与状态灯

- **RESET** 单击重启，保留 Zigbee 配网信息。
- **BOOT** 在固件运行时长按 5 秒，看到红灯快闪后松开，清除配网信息并重启。随后需重新开放 Permit Join。
- **手动烧录模式**。按住 BOOT，按一下 RESET，再松开 BOOT。

| 灯号 | 含义 |
| --- | --- |
| 红 → 绿 → 蓝，各 0.5 秒 | 上电自检 |
| 白色常亮 | 正在初始化或等待首轮采样 |
| 蓝色慢闪 / 黄色慢闪 | 搜索新网络 / 恢复已保存的网络 |
| 蓝色双闪 | 已退出 Zigbee 网络 |
| 绿色常亮 | 已入网且本地采样正常 |
| 紫色单闪 / 橙色双闪 | 已入网但无样本 / 已入网但本轮采样失败 |
| 红色常亮 / 快闪 | 初始化或任务故障 / 等待松开 BOOT 执行配网重置 |

WS2812 接 GPIO8，默认使用 RGB 字节顺序。如果自检呈现绿、红、蓝，在 `idf.py menuconfig` 的 **ZEMS board status LED → WS2812 color byte order** 选择 GRB，再重新构建。

## 日志与验收

| 现象 | 如何判断 |
| --- | --- |
| `BDB Steering failed: BDB status=0x03` | 新入网时确认 Permit Join 仍开放。固件每次失败后等待 2 秒再试，单次扫描耗时另计。 |
| `Startup BDB` 显示 `factory_new=0 joined=0` | 设备识别到旧网络，但当前恢复失败。保留接收端的设备记录，对照协调器日志和实际接收条件。固件候选父节点的最低 LQI 为 32。 |
| 串口有温湿度，MQTT 没有新值 | 核对端点是否完成 Interview、转换器是否加载，以及 Reconfigure 是否成功。 |
| `CRC mismatch`、NACK 或读写超时 | 检查供电、接地、SDA/SCL 和上拉。恢复连接后，等待下一轮发现。 |

推荐先在 Bus 0 验证 EP1，再断电换到 Bus 1 验证 EP33。随后测试保留配网的 RESET、端点上报和 BOOT 重置后重新入网。

## 源码结构

| 目录 | 职责 |
| --- | --- |
| [main/](main) | 板级引脚配置、采样调度、BOOT 和 RGB 状态灯 |
| [components/i2c_bus/](components/i2c_bus) | 两条 I²C 总线的初始化、探测和限时读写 |
| [components/sensor_drivers/](components/sensor_drivers) | 驱动注册、协议识别和 SHT4x 数据读取 |
| [components/sensor_manager/](components/sensor_manager) | 实例发现、采样状态和恢复 |
| [components/zigbee_manager/](components/zigbee_manager) | Zigbee 端点、配网与恢复、ZCL 属性 |
| [zigbee2mqtt/](zigbee2mqtt) | 外部转换器及上报配置 |
