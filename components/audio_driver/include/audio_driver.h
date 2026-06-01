#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"
#include "hal/gpio_types.h"

#define AUDIO_DIN_PIN   GPIO_NUM_8
#define AUDIO_BCLK_PIN  GPIO_NUM_9
#define AUDIO_WS_PIN    GPIO_NUM_10

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  初始化 I2S 音频驱动并创建音频任务
 *
 * @return
 *      - ESP_OK    成功
 *      - others    ESP-IDF 错误码
 */
esp_err_t audio_init(void);

/**
 * @brief  从文件流式播放 MP3 音频（非阻塞，通过任务处理）
 *
 * @param[in]  filepath  MP3 文件路径（如 "/spiffs/sun.mp3"）
 *
 * @return
 *      - ESP_OK             成功
 *      - ESP_ERR_INVALID_ARG 参数无效
 *      - ESP_FAIL           文件打开失败
 */
esp_err_t audio_play_mp3(const char *filepath);

/**
 * @brief  通过 I2S 播放原始 PCM 数据（非阻塞，通过任务处理）
 *
 * @param[in]  pcm_data  PCM 数据缓冲区指针（需保持有效）
 * @param[in]  pcm_size  PCM 数据大小（字节）
 *
 * @return
 *      - ESP_OK             成功
 *      - ESP_ERR_INVALID_ARG 参数无效
 */
esp_err_t audio_play_pcm(uint8_t *pcm_data, size_t pcm_size);

/**
 * @brief  停止当前播放
 *
 * @return
 *      - ESP_OK    成功
 */
esp_err_t audio_stop(void);

/**
 * @brief  检查是否正在播放
 *
 * @return true 正在播放，false 未播放
 */
bool audio_is_playing(void);

#ifdef __cplusplus
}
#endif
