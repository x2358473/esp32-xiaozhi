# 格子派 AI-2E（gezipai）变更记录

本文件只记录 `main/boards/gezipai/` 相关的实现变更，便于后续迭代、回退和查询。
板卡引脚、编译变体和已知问题见 [`README.md`](README.md)。

记录顺序：新 → 旧。

## 2026-11-26 故事云与媒体播放接入

### 变更

- `config.h`
  - 增加 `STORY_SERVICE_BASE`，指向故事云服务地址。
  - 配置故事云 API key（密钥不在此文档重复记录）。
- `gezipai_board.cc`
  - 新增板级 MCP 工具：
    - `self.story.play`
    - `self.story.stop`
    - `self.story.setup`
  - 工具通过 `Application` 的公共媒体接口控制播放，不直接操作音频任务。
- `main/application.h` / `main/application.cc`（本板依赖的公共接口）
  - 新增 `PlayMediaUrl(const std::string& url)`。
  - 新增 `StopMediaPlayback()`。
  - 新增 `IsMediaPlaybackActive() const`。
- `config.json`
  - 增加 `gezipai-mq` 变体，使用
    `CONFIG_OTA_URL="http://mq.luobonas.cn:18002/xiaozhi/ota/"`。
  - 板卡上报类型仍为 `gezipai`。

### 构建与产物

- 构建使用：
  - ESP-IDF `release/v6.1`
  - `IDF_SKIP_CHECK_SUBMODULES=1`（本机未初始化 esp32c3 蓝牙 submodule）
- 产物：
  - `releases/gezipai_storycloud_merged.bin`
    - SHA256 `88CABD2D58B92299FB5B9DDE4626ABCED9A103FCE198AC08FAF3359A89195375`
  - `releases/gezipai_mq_merged.bin`
    - SHA256 `8155D7D37580C73F11009BF2659AAD4175FBD0DCF5D059BD4BB3E967F807E35E`

### 验证

- 故事云健康检查正常，故事条目与媒体目录可读。
- 音频资源为 Ogg/Opus、24 kbps、24 kHz 单声道；Range 请求返回 `206`。
- 板级构建错误数为 `0`。
- 实机播放、工具调用和长音频中断行为仍需按硬件版本复核。

### 回退

- 移除 `gezipai_board.cc` 中的三个故事工具。
- 移除 `config.h` 中的故事云地址与 key。
- 移除 `config.json` 中的 `gezipai-mq` 变体。
- 如需撤销公共媒体接口，删除 `application.h/.cc` 中的三个方法。
- 回退后重新编译；不要把旧音频目录或密钥写入板级默认配置。
