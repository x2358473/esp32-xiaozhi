#ifndef _VB6824_AUDIO_CODEC_H
#define _VB6824_AUDIO_CODEC_H

#include <driver/gpio.h>

#include <functional>
#include <string>

#include "audio_codec.h"

// 白日梦话 S3 的音频通路：VB6824 语音芯片（UART1 控制 + 内部 ADC/DAC）。
// 麦克风与喇叭直接接在 VB6824 上，ESP32 侧只做 UART 命令与音频帧收发，不创建 I2S 通道。
//
// 方向约定（对应驱动 Kconfig 的 OPUS_16K_20MS_PCM_16K 类型）：
//   VB6824 -> ESP32 : Opus 16 kHz / 20 ms / 单声道，40 字节一帧，需在此解码成 PCM16
//   ESP32  -> VB6824: PCM 16 kHz / 单声道 16 bit
class Vb6824AudioCodec : public AudioCodec {
public:
    Vb6824AudioCodec(gpio_num_t tx, gpio_num_t rx);
    ~Vb6824AudioCodec() override;

    // VB6824 自行完成离线唤醒，唤醒词通过 UART 上报。
    void OnWakeUp(std::function<void(std::string)> callback) { on_wake_up_ = std::move(callback); }

    void SetOutputVolume(int volume) override;
    void EnableInput(bool enable) override;
    void EnableOutput(bool enable) override;
    void Start() override;

protected:
    int Read(int16_t* dest, int samples) override;
    int Write(const int16_t* data, int samples) override;

private:
    void OnVoiceCommand(char* command, uint16_t len);
    std::function<void(std::string)> on_wake_up_;
    bool volume_applied_ = false;

    void* opus_dec_ = nullptr;      // esp_opus_dec 句柄
    int16_t pcm_buf_[320] = {};     // 一帧 20 ms = 320 采样
    int pcm_avail_ = 0;             // pcm_buf_ 里尚未取走的采样数

    // 诊断计数：确认 VB6824 的音频帧是否真的在流动
    uint32_t rx_frames_ = 0;
    uint32_t tx_bytes_ = 0;
};

#endif  // _VB6824_AUDIO_CODEC_H
