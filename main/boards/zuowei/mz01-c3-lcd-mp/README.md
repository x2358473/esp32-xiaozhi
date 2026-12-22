# Zuowei C3 Realtime LCD MP (`zuowei-c3-realtime-lcd-mp`)

ESP32-C3（8 MB Flash）AI 语音设备，出厂固件 `1.9.3`。硬件参数由原厂固件
`factory-app-1.9.3.elf` 的 IDA/Ghidra 只读反汇编确认；完整取证、函数地址和已知差异见
[REVERSE-ENGINEERING.md](REVERSE-ENGINEERING.md)。

- 屏幕：ST7789，SPI2，240×240；MOSI=GPIO1、SCLK=GPIO3、CS=GPIO12、DC=GPIO0、RST=GPIO2、背光=GPIO5。
- 音频：VB6824，UART TX=GPIO20、RX=GPIO10，16 kHz 单声道。
- 电源：GPIO13 电源保持（高有效）；GPIO21 充电检测（高=充电中）；GPIO4/ADC1_CH4 电池采样。
- 按键：GPIO9 电源/对话（长按断电）、GPIO8 音量加、GPIO7 音量减。

构建：

```bash
python3 scripts/build.py zuowei/mz01-c3-lcd-mp --name zuowei-c3-realtime-lcd-mp --language zh-CN
```

注意：出厂分区（ota_0@0x100000、model、无 assets）与本仓库使用的 `partitions/v2/8m.csv`
不同。首次换成本仓库固件需要写新的 bootloader、分区表、app 与 assets；不要擦除 NVS
（0x9000–0xD000），并先用整片备份保留回退路径。仅适用于对应硬件的单台设备，硬件详情
以实机验证为准。

## 已验证（2026-12-22，COM4 实机）

- 在 `ssh xz` 上用 ESP-IDF `v6.1-dirty` 构建成功，app 约 2.1 MB，assets 约 949 KB。
- 写入 bootloader@0x0、partition-table@0x8000、otadata@0xD000、app@0x20000、assets@0x600000；
  没有写入或擦除 NVS。esptool 所有写入块校验通过。
- 新固件启动日志：`App version: 2.6.0`、`SKU=zuowei-c3-realtime-lcd-mp`、
  `Running partition: ota_0`，VB6824 codec 启动，Wi-Fi 连接并进入 `idle`。
- 电池 monitor 读到充电中、约 693 mV 并显示 100%；源码在 `idle` 后未见崩溃。

实机仍需人工确认：屏幕是否正立且颜色正常、音量键单击/长按、电源键长按断电、VB6824
唤醒词和语音收发。当前版本只恢复了核心的对话/音频/显示/电池/音量功能，未复刻出厂固件
的全部厂家 MCP 工具（闹钟、屏幕角度等）；启动时 IDF 对 GPIO12/13 的冲突告警来自该板
复用部分内部 Flash 相关引脚，出厂固件也使用同一引脚表，暂不影响启动和联网。

## 2026-12-22 实机反馈修正

- 屏幕方向：重新核对原厂 `ZwLcdDisplayMp` 后确认，原厂不是软件旋转，而是
  `sw_rotate=0` 的硬件旋转：`lv_display_set_rotation(..., LV_DISPLAY_ROTATION_90)`
  配合 ST7789 240×320 GRAM 居中所需的 `lv_display_set_offset(..., 80, 0)`。
  本板复用该方式，`SpiLcdDisplay` 新增默认值为 0 的旋转参数，不改变其他板。
- 表情：应用先请求 `robot_2`，打包的 `noto-color-emoji_64` 没有该名字，映射为
  `neutral`；C3 无 PSRAM 且图像缓存为 0，运行时 LodePNG 解码内存不足。现将内置的
  21 张 64×61 彩色表情预解码成 RGB565A8 常量位图直接交给 LVGL（`zuowei_emoji_bitmaps.h`），
  不再需要 PNG 解码临时内存；同时参考白日梦话 S3 使用暗色主题、顶栏/状态栏内缩、
  固定 64×64 表情框居中、底部四行文字带内滚动。
- 音量：补齐 GPIO8/7 的按下/抬起状态、单击 ±10、长按 100/0、双键组合以及串口日志；
  按白日梦话布局，把顶栏时间临时替换为“音量 N”约 1.5 秒，再恢复时间。
- 最终 app 保存在 `backups/zuowei-c3-realtime-lcd-mp/build-20261222d/xiaozhi.bin`，
  SHA-256 `77786b60b40dd9e202484a4c63827ac9ddeb00a21de1ba5be6118bdded916aa7`；
  已刷入 `ota_0`，写入校验通过，未擦写 NVS。启动日志显示静态表情 `64x61`、
  `free sram: 35132 minimal sram: 15976`，进入 `idle` 并持续运行。

## 对讲机测试分支

本分支（`feat/xingzhi-1.54-ptt`）仅用于测试按住说话模式：

- BOOT（GPIO9）恢复主分支行为：正常单击切换对话，开机阶段单击配网，长按 3 秒释放
  GPIO13 电源保持。实机诊断确认按住 GPIO9 约 1.94 秒即触发 Brownout 复位，因此不能
  把 BOOT 当作长按对讲键。
- 音量减（GPIO7）单击仍是音量减 10；按住约 300 ms 后进入手动监听，松开后停止采集并
  等待回答。原长按音量减归零让位给对讲。
- 音量加（GPIO8）保持单击音量加 10、长按音量 100；音量加、音量减同时短按仍切换
  服务端 AEC。取消音量双键长按关机。
