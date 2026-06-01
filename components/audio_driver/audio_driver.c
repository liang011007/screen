#include "audio_driver.h"
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/i2s_std.h"
#include "esp_audio_dec_default.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_audio_simple_dec.h"
#include "esp_heap_caps.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "audio_driver";

/*====================================================================*
 *                         常量与类型定义                               *
 *====================================================================*/
#define AUDIO_TASK_STACK_SIZE   4096   /* 音频任务栈大小 */
#define AUDIO_TASK_PRIORITY     5      /* 音频任务优先级 */
#define AUDIO_QUEUE_LENGTH      4      /* 命令队列长度 */
#define PCM_BUF_SIZE            8192   /* PCM 输出缓冲区大小 */
#define FILE_CHUNK_SIZE         4096   /* 文件读取块大小 */
#define AUDIO_FILEPATH_MAX      64     /* 文件路径最大长度 */

/** 音频命令类型 */
typedef enum {
    AUDIO_CMD_PLAY_MP3,      /* 播放 MP3 */
    AUDIO_CMD_PLAY_PCM,      /* 播放 PCM */
    AUDIO_CMD_STOP,          /* 停止播放 */
} audio_cmd_type_t;

/** 音频命令结构体 */
typedef struct {
    audio_cmd_type_t type;  /* 命令类型 */
    union {
        struct {
            uint8_t *data;  /* 数据指针 */
            size_t   size;  /* 数据大小 */
        } buf;
        char filepath[AUDIO_FILEPATH_MAX];  /* 文件路径 */
    };
} audio_cmd_t;

/*====================================================================*
 *                         全局静态变量                                 *
 *====================================================================*/
static i2s_chan_handle_t   tx_handle        = NULL;  /* I2S 发送通道句柄 */
static TaskHandle_t        audio_task_handle = NULL;  /* 音频任务句柄 */
static QueueHandle_t       audio_cmd_queue   = NULL;  /* 音频命令队列 */
static volatile bool       is_playing        = false; /* 播放状态标志 */
static uint32_t            i2s_sample_rate   = 0;    /* I2S 当前采样率 */
static bool                mp3_registered    = false; /* MP3 解码器已注册标志 */

/*====================================================================*
 *                       PCM 播放（I2S 输出）                           *
 *====================================================================*/
static esp_err_t audio_set_sample_rate(uint32_t sample_rate)
{
    if (sample_rate == i2s_sample_rate) {
        return ESP_OK;  /* 无需变更 */
    }

    esp_err_t ret = i2s_channel_disable(tx_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "禁用 I2S 通道失败: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    ret = i2s_channel_reconfig_std_clock(tx_handle, &clk_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "设置 I2S 时钟失败: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = i2s_channel_enable(tx_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "重新启用 I2S 失败: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_sample_rate = sample_rate;
    ESP_LOGI(TAG, "I2S 采样率已切换为 %luHz", (unsigned long)sample_rate);
    return ESP_OK;
}

static esp_err_t pcm_write(const uint8_t *pcm_data, size_t pcm_size)
{
    size_t bytes_written = 0;
    esp_err_t ret = i2s_channel_write(tx_handle, pcm_data, pcm_size,
                                      &bytes_written, portMAX_DELAY);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S 写入失败: %s (written=%u/%u)", esp_err_to_name(ret),
                 (unsigned)bytes_written, (unsigned)pcm_size);
    }
    return ret;
}

static esp_err_t audio_play_mp3_file_internal(const char *filepath)
{
    if (filepath == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (mp3_registered == false) {
        esp_audio_dec_register_default();
        esp_audio_simple_dec_register_default();
        ESP_LOGI(TAG, "MP3 解码器已注册");
        mp3_registered = true;
    }

    /* 打开 MP3 文件 */
    FILE *fp = fopen(filepath, "rb");
    if (fp == NULL) {
        ESP_LOGE(TAG, "打开 MP3 文件失败: %s", filepath);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "MP3 文件已打开: %s", filepath);

    /* 打开简单解码器 */
    esp_audio_simple_dec_handle_t dec_handle = NULL;
    esp_audio_simple_dec_cfg_t dec_cfg = {
        .dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
        .dec_cfg = NULL,
        .cfg_size = 0,
        .use_frame_dec = false, //需要解析帧头
    };
    esp_audio_err_t audio_err = esp_audio_simple_dec_open(&dec_cfg, &dec_handle);
    if (audio_err != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "打开 MP3 解码器失败: %d", audio_err);
        fclose(fp);
        return ESP_FAIL;
    }

    /* 分配读写缓冲：read_buf 可用 PSRAM，pcm_buf 需内部内存给 I2S DMA */
    uint8_t *read_buf =heap_caps_malloc(FILE_CHUNK_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *pcm_buf = heap_caps_malloc(PCM_BUF_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (read_buf == NULL || pcm_buf == NULL) {
        ESP_LOGE(TAG, "分配内存失败");
        free(read_buf);
        free(pcm_buf);
        esp_audio_simple_dec_close(dec_handle);
        fclose(fp);
        return ESP_ERR_NO_MEM;
    }

    esp_audio_simple_dec_out_t out = {
        .buffer = pcm_buf,
        .len = PCM_BUF_SIZE,
        .decoded_size = 0,
    };

    /* 解码循环：逐块读取文件并解码输出到 I2S */
    while (is_playing == true) {
        size_t bytes_read = fread(read_buf, 1, FILE_CHUNK_SIZE, fp);
        bool eos = feof(fp);
  
        esp_audio_simple_dec_raw_t raw = {
            .buffer = read_buf,
            .len = bytes_read,
            .eos = eos,
            .consumed = 0,
        };

        while (raw.consumed < raw.len) {
            audio_err = esp_audio_simple_dec_process(dec_handle, &raw, &out);

            if (audio_err == ESP_AUDIO_ERR_OK && out.decoded_size > 0) {
                esp_audio_simple_dec_info_t dec_info;
                if (esp_audio_simple_dec_get_info(dec_handle, &dec_info) == ESP_AUDIO_ERR_OK) {
                    /* 动态匹配采样率 */
                    if (dec_info.sample_rate != i2s_sample_rate) {
                        audio_set_sample_rate(dec_info.sample_rate);
                    }
                    /* 立体声转单声道混音 */
                    if (dec_info.channel == 2) {
                        size_t frames = out.decoded_size / 4;   // 每帧 4 字节 (L+R)
                        int16_t *pcm = (int16_t *)out.buffer;
                        for (size_t i = 0; i < frames; i++) {
                            pcm[i] = (pcm[i * 2] + pcm[i * 2 + 1]) / 2;
                        }
                        out.decoded_size = frames * 2;          // 单声道后减半
                    }
                }
                pcm_write(out.buffer, out.decoded_size);
                out.decoded_size = 0;
            } else if (audio_err == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                ESP_LOGW(TAG, "PCM 缓冲不足，需要: %d", out.needed_size);
                break;
            }

            /* 向前推进缓冲区，处理剩余数据 */
            raw.len -= raw.consumed;
            raw.buffer += raw.consumed;

            if (!is_playing) {
                break;
            }
        }

        if (eos || bytes_read == 0) {
            break;
        }
    }

    is_playing = false;
    free(read_buf);
    free(pcm_buf);
    esp_audio_simple_dec_close(dec_handle);
    fclose(fp);

    ESP_LOGI(TAG, "MP3 播放完成: %s", filepath);
    return ESP_OK;
}


/*====================================================================*
 *                        音频 Task 主循环                               *
 *====================================================================*/
static void audio_task(void *arg)
{
    audio_cmd_t cmd;

    ESP_LOGI(TAG, "音频任务已启动");

    while (1) {
        /* 阻塞等待命令 */
        if (xQueueReceive(audio_cmd_queue, &cmd, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        switch (cmd.type) {
        
        case AUDIO_CMD_PLAY_PCM:
            if (is_playing==false) {
                ESP_LOGI(TAG, "开始播放 PCM 数据");
                is_playing = true;
            }
            pcm_write(cmd.buf.data, cmd.buf.size);
            break;

        case AUDIO_CMD_PLAY_MP3:
            if (is_playing==false) {
                ESP_LOGI(TAG, "开始播放 MP3 文件: %s", cmd.filepath);
                is_playing = true;
            }
            audio_play_mp3_file_internal(cmd.filepath);
            break;


        case AUDIO_CMD_STOP:
            ESP_LOGI(TAG, "停止播放");
            is_playing = false;
            break;

        default:
            break;
        }
    }
}

/*====================================================================*
 *                         公开 API                                     *
 *====================================================================*/
esp_err_t audio_init(void)
{
    esp_err_t ret;

    /* ---------- I2S 初始化 ---------- */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    ret = i2s_new_channel(&chan_cfg, &tx_handle, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "创建 I2S 通道失败: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = AUDIO_BCLK_PIN,
            .ws   = AUDIO_WS_PIN,
            .dout = AUDIO_DIN_PIN,
            .din  = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };
    ret = i2s_channel_init_std_mode(tx_handle, &std_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "初始化 I2S 标准模式失败: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = i2s_channel_enable(tx_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "启用 I2S 通道失败: %s", esp_err_to_name(ret));
        return ret;
    }

    /* ---------- 创建命令队列 ---------- */
    audio_cmd_queue = xQueueCreate(AUDIO_QUEUE_LENGTH, sizeof(audio_cmd_t));
    if (audio_cmd_queue == NULL) {
        ESP_LOGE(TAG, "创建音频命令队列失败");
        return ESP_ERR_NO_MEM;
    }

    /* ---------- 创建音频任务 ---------- */
    BaseType_t task_ret = xTaskCreate(audio_task, "audio_task",
                                      AUDIO_TASK_STACK_SIZE, NULL,
                                      AUDIO_TASK_PRIORITY, &audio_task_handle);
    if (task_ret != pdPASS) {
        ESP_LOGE(TAG, "创建音频任务失败");
        vQueueDelete(audio_cmd_queue);
        audio_cmd_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    i2s_sample_rate = 48000;
    ESP_LOGI(TAG, "音频驱动初始化完成");
    return ESP_OK;
}

/*--------------------------------------------------------------------*/
esp_err_t audio_play_mp3(const char *filepath)
{
    if (filepath == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (audio_cmd_queue == NULL || audio_task_handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 先发送停止命令，中断当前播放 */
    audio_cmd_t stop_cmd = { .type = AUDIO_CMD_STOP };
    xQueueSend(audio_cmd_queue, &stop_cmd, 0);

    /* 发送 MP3 文件播放命令到队列 */
    audio_cmd_t cmd = {
        .type = AUDIO_CMD_PLAY_MP3,
    };
    strncpy(cmd.filepath, filepath, AUDIO_FILEPATH_MAX - 1);
    cmd.filepath[AUDIO_FILEPATH_MAX - 1] = '\0';

    if (xQueueSend(audio_cmd_queue, &cmd, portMAX_DELAY) != pdTRUE) {
        ESP_LOGE(TAG, "发送 MP3 命令失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}

/*--------------------------------------------------------------------*/
esp_err_t audio_play_pcm(uint8_t *pcm_data, size_t pcm_size)
{
    if (pcm_data == NULL || pcm_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (audio_cmd_queue == NULL || audio_task_handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 先发送停止命令，中断当前播放 */
    audio_cmd_t stop_cmd = { .type = AUDIO_CMD_STOP };
    xQueueSend(audio_cmd_queue, &stop_cmd, 0);

    /* 发送 PCM 播放命令到队列 */
    audio_cmd_t cmd = {
        .type = AUDIO_CMD_PLAY_PCM,
        .buf ={
            .data = pcm_data,
            .size = pcm_size
        }
    };
    if (xQueueSend(audio_cmd_queue, &cmd, portMAX_DELAY) != pdTRUE) {
        ESP_LOGE(TAG, "发送 PCM 命令失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}

/*--------------------------------------------------------------------*/
esp_err_t audio_stop(void)
{
    if (audio_cmd_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    audio_cmd_t cmd = { .type = AUDIO_CMD_STOP };
    if (xQueueSend(audio_cmd_queue, &cmd, 0) != pdTRUE) {
        ESP_LOGW(TAG, "发送停止命令失败");
        return ESP_FAIL;
    }

    return ESP_OK;
}

/*--------------------------------------------------------------------*/
bool audio_is_playing(void)
{
    return is_playing;
}
