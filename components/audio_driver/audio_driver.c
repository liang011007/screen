#include "audio_driver.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>


static const char *TAG = "audio_driver";

static i2s_chan_handle_t s_tx_chan = NULL;
static bool s_i2s_enabled = false;


void audio_enable(void)
{
    if(!s_i2s_enabled) 
    {
        i2s_channel_enable(s_tx_chan);
        s_i2s_enabled = true;
    }
}

void audio_disable(void)
{
    if(s_i2s_enabled) 
    {
        i2s_channel_disable(s_tx_chan);
        s_i2s_enabled = false;
    }
  
}

/* ---- 提供给 audio_player 的回调函数 ---- */

static esp_err_t audio_write_fn(void *audio_buffer, size_t len, size_t *bytes_written, uint32_t timeout_ms)
{
    /* 用 1 秒超时代替 portMAX_DELAY，防止 I2S 卡死导致整个系统冻结 */
    esp_err_t ret = i2s_channel_write(s_tx_chan, audio_buffer, len, bytes_written, pdMS_TO_TICKS(1000));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S write timeout or error, recovering...");
        /* 尝试复位 I2S */
        audio_disable();
        audio_enable();
        *bytes_written = 0;
        return ESP_OK;  /* 返回成功，让音频任务继续 */
    }
    return ret;
}


static esp_err_t audio_mute_fn(AUDIO_PLAYER_MUTE_SETTING setting)
{
    if (setting == AUDIO_PLAYER_MUTE) {
        gpio_set_level(AUDIO_SD_PIN, 0);   // SD=LOW → 关断功放
        ESP_LOGD(TAG, "mute ON (SD=LOW)");
    } else {
        gpio_set_level(AUDIO_SD_PIN, 1);   // SD=HIGH → 开启功放
        ESP_LOGD(TAG, "mute OFF (SD=HIGH)");
    }
    return ESP_OK;
}

static esp_err_t audio_reconfig_clk(uint32_t rate, uint32_t bits_cfg, i2s_slot_mode_t ch)
{
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG((i2s_data_bit_width_t)bits_cfg, ch),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = AUDIO_BCLK_PIN,
            .ws = AUDIO_WS_PIN,
            .dout = AUDIO_DIN_PIN,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };

    audio_disable();
    esp_err_t ret = i2s_channel_reconfig_std_clock(s_tx_chan, &std_cfg.clk_cfg);
    ret = i2s_channel_reconfig_std_slot(s_tx_chan, &std_cfg.slot_cfg);
    audio_enable();
    return ret;
}

/* ================================================================== *
 *  公开 API                                                           *
 * ================================================================== */

void audio_init(void)
{
    // 0. 配置 MAX98357A SD 引脚（默认高电平，功放开启）
    gpio_config_t sd_cfg = {
        .pin_bit_mask = BIT64(AUDIO_SD_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&sd_cfg);
    gpio_set_level(AUDIO_SD_PIN, 1);   // 初始：开启功放

    // 1. 初始化 I2S 通道
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &s_tx_chan, NULL));

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = AUDIO_BCLK_PIN,
            .ws = AUDIO_WS_PIN,
            .dout = AUDIO_DIN_PIN,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };

    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_tx_chan, &std_cfg));
    audio_enable();

    ESP_LOGI(TAG, "I2S initialized (BCLK=%d, WS=%d, DIN=%d)",
             AUDIO_BCLK_PIN, AUDIO_WS_PIN, AUDIO_DIN_PIN);

    // 2. 初始化 audio_player 库
    audio_player_config_t config = {
        .mute_fn   = audio_mute_fn,
        .write_fn  = audio_write_fn,
        .clk_set_fn = audio_reconfig_clk,
        .priority  = 5,
        .coreID    = 0,
    };

    ESP_ERROR_CHECK(audio_player_new(config));
    ESP_LOGI(TAG, "Audio player initialized");
}

/* ================================================================== *
 *  播放控制 API                                                        *
 * ================================================================== */

esp_err_t audio_play_mp3(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        ESP_LOGE(TAG, "打开文件失败: %s", path);
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t ret = audio_player_play(fp);
    if (ret != ESP_OK) {
        fclose(fp);
        ESP_LOGE(TAG, "audio_player_play 失败: %s", path);
    } else {
        ESP_LOGI(TAG, "开始播放: %s", path);
    }
    return ret;
}

esp_err_t audio_stop(void)
{
    return audio_player_stop();
}

esp_err_t audio_pause(void)
{
    esp_err_t ret = audio_player_pause();
    if (ret == ESP_OK) {
        audio_mute_fn(AUDIO_PLAYER_MUTE);   // SD=LOW → 暂停时关断功放
    }
    return ret;
}

esp_err_t audio_resume(void)
{
    audio_mute_fn(AUDIO_PLAYER_UNMUTE);     // SD=HIGH → 恢复前开启功放
    esp_err_t ret = audio_player_resume();
    return ret;
}

audio_player_state_t audio_get_state(void)
{
    return audio_player_get_state();
}

/* ================================================================== *
 *  MP3 时长解析                                                        *
 * ================================================================== */

esp_err_t audio_get_mp3_duration_ms(const char *path, uint32_t *ms)
{
    if (!ms) return ESP_ERR_INVALID_ARG;
    *ms = 0;

    FILE *fp = fopen(path, "rb");
    if (!fp) return ESP_ERR_NOT_FOUND;

    uint8_t buf[1024];
    size_t n;
    int sync_off = -1, total_frames = 0;
    size_t id3_skip = 0;

    /* ---- 跳过 ID3v2 ---- */
    n = fread(buf, 1, 10, fp);
    if (n >= 10 && memcmp(buf, "ID3", 3) == 0) {
        id3_skip = ((buf[6]&0x7f)<<21)|((buf[7]&0x7f)<<14)|((buf[8]&0x7f)<<7)|(buf[9]&0x7f);
        id3_skip += 10;
        fseek(fp, (long)id3_skip, SEEK_SET);
    }

    /* ---- 找第一个帧同步字 0xFFE0 ---- */
    n = fread(buf, 1, sizeof(buf), fp);
    if (n < 4) { fclose(fp); return ESP_FAIL; }
    for (size_t i = 0; i < n - 3; i++) {
        if (buf[i] == 0xFF && (buf[i+1] & 0xE0) == 0xE0) { sync_off = (int)i; break; }
    }
    if (sync_off < 0) { fclose(fp); return ESP_FAIL; }

    uint8_t *fh = buf + sync_off;

    /* ---- 从帧头提取采样率 ---- */
    int ver = (fh[1] >> 3) & 3;     /* 3=MPEG1, 2=MPEG2, 0=MPEG2.5 */
    int sidx = (fh[2] >> 2) & 3;    /* 采样率索引 */
    if (sidx == 3) { fclose(fp); return ESP_FAIL; }
    static const int sr_tab[3][3] = {{44100,48000,32000},{22050,24000,16000},{11025,12000,8000}};
    int sr = sr_tab[ver==3?0:ver==2?1:2][sidx];
    int spf = (ver == 3) ? 1152 : 576;   /* 每帧样本数 */
    int mono = ((fh[2] >> 6) & 3) == 3;  /* 单声道? */
    int side = (ver == 3) ? (mono ? 17 : 32) : (mono ? 9 : 17);

    /* ---- 查找 Xing/Info 头（VBR 文件） ---- */
    int xo = sync_off + 4 + side;
    if ((int)n - xo >= 8 &&
        (memcmp(buf + xo, "Xing", 4) == 0 || memcmp(buf + xo, "Info", 4) == 0))
    {
        uint32_t fl;
        memcpy(&fl, buf + xo + 4, 4);
        fl = __builtin_bswap32(fl);
        if (fl & 1) {
            memcpy(&total_frames, buf + xo + 8, 4);
            total_frames = (int)__builtin_bswap32((uint32_t)total_frames);
        }
    }

    /* ---- 计算时长 ---- */
    if (total_frames > 0) {
        *ms = (uint32_t)((uint64_t)total_frames * spf * 1000 / sr);
    } else {
        fseek(fp, 0, SEEK_END);
        long flen = ftell(fp);
        if (flen <= (long)id3_skip) { fclose(fp); return ESP_FAIL; }
        long abytes = flen - (long)id3_skip;
        int br_idx = (fh[2] >> 4) & 0x0F;
        static const int br_tab[16] = {0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0};
        int br = br_tab[br_idx];           /* kbps */
        int pad = (fh[2] >> 1) & 1;
        int fsz = ver == 3 ? (144000 * br / sr + pad) : (72000 * br / sr + pad);
        if (fsz <= 0) { fclose(fp); return ESP_FAIL; }
        *ms = (uint32_t)((uint64_t)(abytes / fsz) * spf * 1000 / sr);
    }

    if (*ms > 0) *ms += 500;  /* 四舍五入 */
    fclose(fp);
    return ESP_OK;
}

