# ESP32-S3 WiFi → USB 有线网卡

把 ESP32-S3 连接的 WiFi 转换为 USB 有线网卡（CDC-NCM）。接上 USB 后，Windows 电脑会识别出一块网卡，电脑通过它访问 WiFi 网络，无需网线。

基于 ESP-IDF 6.3.0，核心代码位于 [`examples/network/sta2eth`](examples/network/sta2eth)。

## 工作原理

```
WiFi 路由器 ──(WiFi STA)── ESP32-S3 ──(USB NCM 虚拟网卡)── Windows 电脑
```

- ESP32-S3 以 STA 模式连接路由器的 WiFi；
- 通过 USB-OTG 口模拟一块 CDC-NCM 网卡，电脑把它当作有线网卡使用；
- 两侧之间做二层转发（L2 bridge），电脑获得的地址与路由器同一网段。

## 硬件

- ESP32-S3 开发板（需要带 USB-OTG 原生 USB 口）
- 一根支持数据传输的 USB 线

开发板通常有两个 USB 口：
- **UART 口**：用于烧录和查看串口日志；
- **USB 口（原生 USB-OTG）**：接电脑后作为有线网卡使用。

## 获取固件（GitHub Actions 云编译）

仓库内置了工作流 [`build-sta2eth-s3.yml`](.github/workflows/build-sta2eth-s3.yml)，在 GitHub 上即可编译：

1. 打开仓库的 **Actions** 标签页，启用 Actions（fork 默认可能关闭）；
2. 选择 `build-sta2eth-s3`，点击 **Run workflow**；
3. 运行完成后，在本次运行的 **Artifacts** 中下载 `sta2eth-esp32s3`，解压得到 `merged-binary.bin`。

## 烧录

使用 UART 口，把 `merged-binary.bin` 写入地址 `0x0`：

```bash
pip install esptool
esptool --chip esp32s3 --port <串口> --baud 921600 write-flash 0x0 merged-binary.bin
```

Windows 串口示例为 `COM3`，Linux 示例为 `/dev/ttyACM0`。如果无法进入下载模式，按住 **BOOT** 键，按一下 **RST** 键，再松开 BOOT 后重新烧录。

## 配置 WiFi

1. 把开发板的 **USB 口**接到电脑，等待系统识别出 NCM 虚拟网卡；
2. 在浏览器打开 **http://192.168.4.1**（或 `http://wifi.settings`）；
3. 点击 **扫描附近网络**，选择或手动输入 WiFi 名称（SSID）和密码，点击 **添加到列表**。可以重复添加多个网络（最多 5 个）；
4. 点击 **保存并重启连接**。板子会按列表顺序依次尝试连接，连上第一个可用的网络为止；
5. 串口日志中会出现 `Trying saved network 1/3: ...` 和 `Wi-Fi STA connected`。

配置页面中的列表顺序就是连接顺序，可以用 **删除** 调整。第一个网络失败后会自动尝试下一个，超过 10 秒未连上即视为失败。

### 通过上电次数重新进入配网

连续**快速断电重启 3 次**（每次上电后在 10 秒内再次断电）会强制进入配网模式，用来在忘记密码或网络变化时重新配置。如果设备持续运行超过 10 秒，计数会清零，不会误触发。

长按 **BOOT** 键（GPIO0）也可以重新进入配网模式。

配置页面没有加密，仅用于初次设置。

## 注意事项

- 目前在 Windows 上的 NCM 驱动绑定情况取决于系统版本，首次使用请确认网卡已出现在「网络连接」中；
- 吞吐量和延迟受 ESP32-S3 性能限制，适合轻量联网场景，不适合大流量下载；
- 本项目是示例性质的代码，未针对生产环境做安全加固。

## 目录结构

| 路径 | 说明 |
| --- | --- |
| `examples/network/sta2eth/` | 项目源码与配置 |
| `.github/workflows/build-sta2eth-s3.yml` | 云端编译工作流 |
| `README_ESP_IDF.md` | 原 ESP-IDF 官方说明 |

## 许可

ESP-IDF 部分遵循 Apache-2.0 许可证（见 [LICENSE](LICENSE)）。示例代码遵循其文件头中声明的许可证（Unlicense OR CC0-1.0）。
