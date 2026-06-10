#pragma once

#include <esp_err.h>
#include <stdbool.h>
#include "audio_player.h"

#define AUDIO_DIN_PIN   GPIO_NUM_19
#define AUDIO_BCLK_PIN  GPIO_NUM_20
#define AUDIO_WS_PIN    GPIO_NUM_21
#define AUDIO_SD_PIN    GPIO_NUM_45

/**
 * @brief 初始化 I2S 音频输出
 */
void audio_init(void);

/**
 * @brief 播放 MP3 文件（路径为挂载点中的绝对路径，如 "/sdcard/test.mp3"）
 * @return ESP_OK 表示已加入播放队列
 */
esp_err_t audio_play_mp3(const char *path);

/**
 * @brief 获取 MP3 文件时长（毫秒）
 * @param path  MP3 文件路径
 * @param[out] ms  返回时长（毫秒），失败时为 0
 * @return ESP_OK 成功，ESP_FAIL 解析失败
 */
esp_err_t audio_get_mp3_duration_ms(const char *path, uint32_t *ms);

/**
 * @brief 停止播放
 */
esp_err_t audio_stop(void);

/**
 * @brief 暂停播放
 */
esp_err_t audio_pause(void);

/**
 * @brief 恢复播放
 */
esp_err_t audio_resume(void);

audio_player_state_t audio_get_state(void);

