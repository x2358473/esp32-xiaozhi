#include "vb6824_audio_codec.h"

#include <cstring>

#include <esp_log.h>

#include "esp_opus_dec.h"
#include "settings.h"
#include "vb6824.h"

#define TAG "Vb6824Codec"

// VB6824 的采集方向是 Opus 16 kHz / 20 ms 单声道（40 字节一帧），
// 播放方向是 PCM 16 kHz 单声道 16 bit。AudioCodec 的接口要求 PCM16，
// 所以 Read() 必须先把 Opus 帧解码成 PCM。
static constexpr int kVbSampleRate = 16000;
static constexpr int kVbFrameMs = 20;
static constexpr int kVbFrameSamples = kVbSampleRate / 1000 * kVbFrameMs;  // 320
static constexpr int kVbOpusPacketMax = 64;

Vb6824AudioCodec::Vb6824AudioCodec(gpio_num_t tx, gpio_num_t rx) {
    input_sample_rate_ = kVbSampleRate;
    output_sample_rate_ = kVbSampleRate;
    input_channels_ = 1;
    output_channels_ = 1;

    esp_opus_dec_cfg_t cfg = {
        .sample_rate = kVbSampleRate,
        .channel = ESP_AUDIO_MONO,
        .frame_duration = ESP_OPUS_DEC_FRAME_DURATION_20_MS,
        .self_delimited = false,
    };
    auto ret = esp_opus_dec_open(&cfg, sizeof(cfg), &opus_dec_);
    if (opus_dec_ == nullptr) {
        ESP_LOGE(TAG, "failed to open opus decoder: %d", ret);
    }

    vb6824_init(tx, rx);
    vb6824_register_voice_command_cb(
        [](char* command, uint16_t len, void* arg) {
            static_cast<Vb6824AudioCodec*>(arg)->OnVoiceCommand(command, len);
        },
        this);
}

Vb6824AudioCodec::~Vb6824AudioCodec() {
    if (opus_dec_ != nullptr) {
        esp_opus_dec_close(opus_dec_);
    }
}

void Vb6824AudioCodec::OnVoiceCommand(char* command, uint16_t len) {
    std::string word(command, len);
    ESP_LOGI(TAG, "voice command: %s", word.c_str());
    if (on_wake_up_) {
        on_wake_up_(word);
    }
}

void Vb6824AudioCodec::Start() {
    Settings settings("audio", false);
    output_volume_ = settings.GetInt("output_volume", output_volume_);
    if (output_volume_ <= 0) {
        ESP_LOGW(TAG, "Output volume value (%d) is too small, using 10", output_volume_);
        output_volume_ = 10;
    }
    EnableInput(true);
    EnableOutput(true);
    ESP_LOGI(TAG, "started, opus in / pcm out, %d Hz mono", kVbSampleRate);
}

void Vb6824AudioCodec::SetOutputVolume(int volume) {
    AudioCodec::SetOutputVolume(volume);
    vb6824_audio_set_output_volume(static_cast<uint8_t>(volume));
}

void Vb6824AudioCodec::EnableInput(bool enable) {
    if (enable == input_enabled_) {
        return;
    }
    vb6824_audio_enable_input(enable);
    AudioCodec::EnableInput(enable);
    if (!enable) {
        pcm_avail_ = 0;
    }
}

void Vb6824AudioCodec::EnableOutput(bool enable) {
    if (enable == output_enabled_) {
        return;
    }
    vb6824_audio_enable_output(enable);
    AudioCodec::EnableOutput(enable);
}

int Vb6824AudioCodec::Read(int16_t* dest, int samples) {
    if (!input_enabled_ || opus_dec_ == nullptr) {
        return 0;
    }

    int produced = 0;
    while (produced < samples) {
        // 先把上次解码剩余的 PCM 交出去
        if (pcm_avail_ > 0) {
            int n = samples - produced;
            if (n > pcm_avail_) {
                n = pcm_avail_;
            }
            memcpy(dest + produced, pcm_buf_, n * sizeof(int16_t));
            memmove(pcm_buf_, pcm_buf_ + n, (pcm_avail_ - n) * sizeof(int16_t));
            pcm_avail_ -= n;
            produced += n;
            continue;
        }

        uint8_t packet[kVbOpusPacketMax];
        int bytes = vb6824_audio_read(packet, sizeof(packet));
        if (bytes <= 0) {
            break;  // 当前没有新帧
        }

        esp_audio_dec_in_raw_t raw = {
            .buffer = packet,
            .len = (uint32_t)bytes,
            .consumed = 0,
            .frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE,
        };
        esp_audio_dec_out_frame_t out = {
            .buffer = (uint8_t*)pcm_buf_,
            .len = (uint32_t)sizeof(pcm_buf_),
            .decoded_size = 0,
        };
        esp_audio_dec_info_t info = {};
        auto ret = esp_opus_dec_decode(opus_dec_, &raw, &out, &info);
        if (ret == ESP_AUDIO_ERR_OK && out.decoded_size > 0) {
            pcm_avail_ = out.decoded_size / sizeof(int16_t);
            rx_frames_++;
            if (rx_frames_ % 100 == 0) {
                ESP_LOGI(TAG, "decoded %u frames, last %u bytes -> %d samples", (unsigned)rx_frames_,
                         (unsigned)bytes, pcm_avail_);
            }
        } else if (ret != ESP_AUDIO_ERR_OK) {
            ESP_LOGW(TAG, "opus decode failed: %d (in %d bytes)", ret, bytes);
        }
    }

    return produced;
}

int Vb6824AudioCodec::Write(const int16_t* data, int samples) {
    if (!output_enabled_) {
        return 0;
    }
    // 首次播音时才下发音量：VB6824 上电后会自己恢复音量，过早设置无效。
    if (!volume_applied_) {
        volume_applied_ = true;
        SetOutputVolume(output_volume_);
    }
    vb6824_audio_write(reinterpret_cast<uint8_t*>(const_cast<int16_t*>(data)), samples * 2);
    tx_bytes_ += samples * 2;
    return samples;
}
