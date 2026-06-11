idf_component_register(SRCS "wifi.c"
                    REQUIRES esp_wifi nvs_flash esp_http_client cjson
                    INCLUDE_DIRS "include")
