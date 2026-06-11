#include "wifi.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_http_client.h" 
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "cJSON.h"
#include "lwip/err.h"
#include "lwip/sys.h"

#define TAG "wifi station"

#define WIFI_CONNECTED_BIT     BIT0
#define WIFI_FAIL_BIT          BIT1
#define WEATHER_REFRESH_BIT    BIT2
#define EXAMPLE_ESP_MAXIMUM_RETRY  5

#define NVS_NAMESPACE "wifi_config"

static EventGroupHandle_t s_wifi_event_group;
static int s_retry_num = 0;

wifi_data_t wifi_data= {0};
wifi_config_t wifi_config = {0};

static char http_response[2048];

/* URL 编码：将非字母数字字符转为 %XX 格式（UTF-8） */
static void url_encode(const char *src, char *dst, size_t dst_size)
{
    if (!src || !dst || dst_size == 0) return;
    size_t pos = 0;
    for (const char *p = src; *p && pos < dst_size - 1; p++) {
        unsigned char c = (unsigned char)*p;
        if ((c >= '0' && c <= '9') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            dst[pos++] = c;
        } else {
            if (pos + 3 >= dst_size) break;
            snprintf(dst + pos, dst_size - pos, "%%%02X", c);
            pos += 3;
        }
    }
    dst[pos] = '\0';
}

static void httpdata_parse(wifi_data_t *wifi_data, char *buffer)
{
    cJSON *root = cJSON_Parse(buffer);
    if (!root) return;

    cJSON *results = cJSON_GetObjectItem(root, "results");
    if (results && cJSON_IsArray(results))
    {
        cJSON *item = cJSON_GetArrayItem(results, 0);
        if (!item) { cJSON_Delete(root); return; }

        cJSON *location = cJSON_GetObjectItem(item, "location");
        cJSON *now = cJSON_GetObjectItem(item, "now");

        if (location)
        {
            cJSON *name = cJSON_GetObjectItem(location, "name");
            if (name) strlcpy(wifi_data->city, name->valuestring, sizeof(wifi_data->city));
        }
        if (now)
        {
            cJSON *text = cJSON_GetObjectItem(now, "text");
            cJSON *temp = cJSON_GetObjectItem(now, "temperature");
            if (text) strlcpy(wifi_data->weather, text->valuestring, sizeof(wifi_data->weather));
            if (temp) strlcpy(wifi_data->wendu, temp->valuestring, sizeof(wifi_data->wendu));
        }
    }
    cJSON_Delete(root);
}

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id) {
        case HTTP_EVENT_ON_DATA:
        {
            size_t current_len = strlen(http_response);
            size_t remaining = sizeof(http_response) - current_len - 1;
            size_t copy_len = (evt->data_len < remaining) ? evt->data_len : remaining;
            if (copy_len > 0) {
                memcpy(http_response + current_len, evt->data, copy_len);
                http_response[current_len + copy_len] = '\0';
            }
            break;
        }
        case HTTP_EVENT_ERROR:
            ESP_LOGE(TAG, "HTTP event error occurred");
            break;
        default:
            break;
    }
    return ESP_OK;
}

static void http_client_task(void* arg)
{
    int http_retry = 0;
    const int max_http_retry = 3;

    while (1) {
        xEventGroupWaitBits(s_wifi_event_group,
                        WIFI_CONNECTED_BIT,
                        pdFALSE, pdFALSE, portMAX_DELAY);
        char url[512];
        char encoded_city[256];
        url_encode(wifi_data.city, encoded_city, sizeof(encoded_city));

        snprintf(url, sizeof(url),
                 "http://api.seniverse.com/v3/weather/now.json?"
                 "key=SudeYBIdriFZ4M3VW&location=%s&language=zh-Hans&unit=c",
                 encoded_city);

        /* 每次迭代重新创建 HTTP 客户端，避免连接状态污染 */
        esp_http_client_config_t client_conf = {
            .url = url,
            .method = HTTP_METHOD_GET,
            .event_handler = http_event_handler,
            .timeout_ms = 15000,
            .max_redirection_count = 2,
        };

        esp_http_client_handle_t client = esp_http_client_init(&client_conf);
        if (!client) {
            ESP_LOGE(TAG, "Failed to init HTTP client, retry in 10s");
            vTaskDelay(pdMS_TO_TICKS(10000));
            continue;
        }

        memset(http_response, 0, sizeof(http_response));
        esp_err_t err = esp_http_client_perform(client);
        int status_code = esp_http_client_get_status_code(client);
        esp_http_client_cleanup(client);

        if (err == ESP_OK && status_code == 200) {
            ESP_LOGI(TAG, "HTTP Status = %d", status_code);

            httpdata_parse(&wifi_data, http_response);
            wifi_data.version++;

            ESP_LOGI(TAG, "City: %s, Weather: %s, Temp: %s°C",
                     wifi_data.city, wifi_data.weather, wifi_data.wendu);

        
            /* 等待：10分钟超时 / 刷新信号 / WiFi重连 */
            xEventGroupClearBits(s_wifi_event_group, WEATHER_REFRESH_BIT);
            xEventGroupWaitBits(s_wifi_event_group, WEATHER_REFRESH_BIT,
                                pdTRUE, pdFALSE, pdMS_TO_TICKS(600000));
            ESP_LOGI(TAG, "Wake up: refresh requested or WiFi reconnected");
        } else {
            ESP_LOGE(TAG, "HTTP request failed: %s (err=%d, status=%d)",
                     esp_err_to_name(err), err, status_code);
            http_retry++;
            if (http_retry < max_http_retry) {
                ESP_LOGI(TAG, "HTTP retry %d/%d after 5s...", http_retry, max_http_retry);
                vTaskDelay(pdMS_TO_TICKS(5000));
            } else {
                ESP_LOGE(TAG, "HTTP max retries reached, waiting 60s");
                http_retry = 0;
                vTaskDelay(pdMS_TO_TICKS(60000));
            }
        }
    }
}

static void event_handler(void* arg, esp_event_base_t event_base,
                                int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        if (s_retry_num < EXAMPLE_ESP_MAXIMUM_RETRY) {
            esp_wifi_connect();
            s_retry_num++;
            ESP_LOGI(TAG, "retry to connect to the AP");
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
        }
        ESP_LOGI(TAG,"connect to the AP fail");
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "got ip:" IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_num = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WEATHER_REFRESH_BIT);
    }
}


void wifi_config_load_from_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS open failed, use defaults"); 
        goto set_default;
    }

    size_t len = sizeof(wifi_data.wifi_ssid);
    err = nvs_get_str(handle, "ssid", wifi_data.wifi_ssid, &len);
    
    len = sizeof(wifi_data.wifi_psd);
    err = nvs_get_str(handle, "password", wifi_data.wifi_psd, &len);
    
    len = sizeof(wifi_data.city);
    err = nvs_get_str(handle, "city", wifi_data.city, &len);
    
    nvs_close(handle);

set_default:
    /* 如果城市为空，默认使用北京并保存到 NVS */
    if (strlen(wifi_data.city) == 0) {
        strlcpy(wifi_data.city, "北京", sizeof(wifi_data.city));
        wifi_config_save_to_nvs();
        ESP_LOGI(TAG, "Default city set to: %s", wifi_data.city);
    }

    ESP_LOGI(TAG, "NVS: ssid=%s, password=%s city=%s", wifi_data.wifi_ssid, wifi_data.wifi_psd, wifi_data.city);
}

void wifi_config_save_to_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS open failed: %s", esp_err_to_name(err));
        return;
    }
    if (strlen(wifi_data.wifi_ssid) > 0)
    {
        nvs_set_str(handle, "ssid",wifi_data.wifi_ssid);
        nvs_set_str(handle, "password",wifi_data.wifi_psd);
    }
    if(strlen(wifi_data.city) > 0)
    {
        nvs_set_str(handle, "city",wifi_data.city);
    }
    nvs_commit(handle);
    nvs_close(handle);
    ESP_LOGI(TAG, "NVS saved");
}

static void wifi_init_sta(void)
{
    s_wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());

    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &event_handler,
                                                        NULL,
                                                        NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT,
                                                        IP_EVENT_STA_GOT_IP,
                                                        &event_handler,
                                                        NULL,
                                                        NULL));

    
    
    strlcpy((char *)wifi_config.sta.ssid, wifi_data.wifi_ssid, sizeof(wifi_config.sta.ssid));
    strlcpy((char *)wifi_config.sta.password, wifi_data.wifi_psd, sizeof(wifi_config.sta.password));

    size_t pwd_len = strlen(wifi_data.wifi_psd);
    if (pwd_len == 0) {
        wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
    } else {
        wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    }
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA) );
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config) );
    ESP_ERROR_CHECK(esp_wifi_start() );

    ESP_LOGI(TAG, "wifi_init_sta finished.");
   
}

void wifi_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
      ESP_ERROR_CHECK(nvs_flash_erase());
      ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    wifi_config_load_from_nvs();

    wifi_init_sta();

    xTaskCreate(http_client_task, "http_client_task", 8192, NULL, 5, NULL);

}
void wifi_city_set(const char *city)
{
    if (!city) return;
    strlcpy(wifi_data.city, city, sizeof(wifi_data.city));
    wifi_config_save_to_nvs();
    ESP_LOGI(TAG, "City set to: %s", wifi_data.city);
}

void wifi_weather_request_refresh(void)
{
    if (s_wifi_event_group) {
        xEventGroupSetBits(s_wifi_event_group, WEATHER_REFRESH_BIT);
        ESP_LOGI(TAG, "Weather refresh requested");
    }
}

int wifi_weather_is_ready(void)
{
    return (strlen(wifi_data.weather) > 0) ? 1 : 0;
}

void wifi_data_set(const char *ssid, const char *psd)
{   
    ESP_LOGI(TAG, "wifi_data_set: ssid='%s', psd='%s', ssid_len=%d, psd_len=%d",
             ssid, psd, strlen(ssid), strlen(psd));
    strlcpy(wifi_data.wifi_ssid, ssid, sizeof(wifi_data.wifi_ssid));
    strlcpy(wifi_data.wifi_psd,  psd,  sizeof(wifi_data.wifi_psd));
    strlcpy((char *)wifi_config.sta.ssid, wifi_data.wifi_ssid, sizeof(wifi_config.sta.ssid));
    strlcpy((char *)wifi_config.sta.password, wifi_data.wifi_psd, sizeof(wifi_config.sta.password));
    wifi_config_save_to_nvs();

    size_t pwd_len = strlen(wifi_data.wifi_psd);
    if (pwd_len == 0) {
        wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
    } else {
        wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    }
    s_retry_num = EXAMPLE_ESP_MAXIMUM_RETRY;
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    s_retry_num = 0;
    esp_wifi_connect();
}