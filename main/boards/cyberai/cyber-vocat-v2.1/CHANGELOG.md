# CyberAI VoCat V2.1 变更记录

本文件只记录 `main/boards/cyberai/cyber-vocat-v2.1/` 相关的实现变更，便于后续迭代、回退和查询。
完整实机记录、引脚和分区说明见 [`docs/cyber-vocat-v2.1-notes.md`](../../../../docs/cyber-vocat-v2.1-notes.md)。

记录顺序：新 → 旧。

## 2026-12-03 设置页改为上滑关闭

### 变更

- `touch_display.cc`
  - 设置页关闭时：下滑打开。
  - 设置页打开时：上滑关闭。
  - 设置页打开时继续下滑：忽略，不重复打开。
  - 从滑条、按钮等控件上开始的拖动仍交给控件，不触发关闭。

### 原因

原逻辑在 `panel_open` 时仍把 `dy > 0` 当作关闭，导致“下拉打开、下拉关闭”，上滑没有反应。

### 验证

- `ssh xz` 编译：`EXIT=0`，`touch_display.cc` 0 warning。
- 只写 app `0x20000`，未改 assets / otadata / NVS。
- otadata 保持 `seq=0x1 state=0x2 crc=0x4743989a`，继续启动 `ota_0`。

### 回退

恢复 `touch_display.cc` 中“设置页打开时下滑关闭”的判断即可；不影响资源配置与授权。

## 2026-12-02 LVGL 通用表情与功能补齐

### 变更

- `config.json`
  - 使用 `CONFIG_USE_DEFAULT_MESSAGE_STYLE=y`。
  - 启用 `CONFIG_USE_MULTILINE_CHAT_MESSAGE=y`。
  - 保留 `CONFIG_USE_DEVICE_AEC=y`。
  - 关闭 emote 风格与 `CONFIG_FLASH_EXPRESSION_ASSETS`。
- 新增 `touch_display.h/.cc`
  - 基于仓库已验证的 `waveshare/esp32-s3-touch-lcd-1.54/touch_display.*` 适配。
  - 继承 `SpiLcdDisplay`，不接管 panel，不另起 LVGL 任务。
  - 下拉打开设置，上滑关闭。
  - 设置页包含音量、亮度、息屏、AEC、配网、关机。
  - 单击不动作，双击切换对话。
- `cyber_vocat.cc`
  - 创建 LVGL pointer indev，由 `Cst816s` 触摸任务喂坐标。
  - 默认 LVGL 风格下旧触摸任务不再直接切换对话，避免与 overlay 手势重复触发。
  - 删除旧 `IdleEyes` 类、成员与调用。
  - 恢复板级息屏定时器，读写 `display/screen_off_min`。
- 360 圆屏安全区
  - `top_bar_` / `status_bar_` 宽度 240，`y=44`。
  - 表情 `emoji_box_` 位于 `y=88` 的中间带。
  - 底栏宽度 260，底部留 56px，固定 4 行高度，超长文本内部滚动。
  - 设置面板 280x300 居中，内容收进圆形安全区。

### 验证

- `ssh xz` 编译：`EXIT=0`，`cyber_vocat.cc` / `touch_display.cc` 0 warning。
- 新固件写入 `ota_0`，assets 写入 `0x800000`，均通过 hash 校验。
- 启动日志：`Ota: Current version: 2.6.0`，WiFi 使用保存凭据连接成功。
- 未写 `0x9000` NVS，未使用 `0x0` full flash，未改 OTA URL / 板型 identity / 绑定逻辑。

### 已知注意

- `esp_ota_select_entry_t` 是 32 字节：
  `ota_seq(4) + seq_label(20) + ota_state(4) + crc(4)`。
  不能按 16 字节手写 otadata，否则 bootloader 会判定无效并回落旧槽。
- 下拉设置、状态栏、四行文字和触摸手势的最终观感需要实机确认。

## 2026-12-02 初次切换到 LVGL

### 变更

- 从 emote 表情风格切换到默认 LVGL 消息风格。
- 表情资源改为 `noto-color-emoji_64`。
- 新增板级显示子类以调整圆形安全区布局。

### 回退

完整回退步骤和旧 emote 配置见 `docs/cyber-vocat-v2.1-notes.md` 的 §19.4。
回退时仍需保留 NVS、otadata 和授权信息。
