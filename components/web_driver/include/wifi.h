#pragma once

typedef struct
{
    char wifi_ssid[64];
    char wifi_psd[32];
    char city[64];
    char weather[64];
    char wendu[64];
    int version;  /* 递增计数器，UI 用此判断数据是否更新 */
} wifi_data_t;

extern wifi_data_t wifi_data;

void wifi_init(void);
void wifi_config_load_from_nvs(void);
void wifi_config_save_to_nvs(void);
void wifi_data_set(const char *ssid, const char *psd);
void wifi_city_set(const char *city);
void wifi_weather_request_refresh(void);
int wifi_weather_is_ready(void);
void wifi_config_save_to_nvs(void);