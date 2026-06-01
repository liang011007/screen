idf_component_register(SRCS "audio_driver.c"
                    REQUIRES esp_audio_codec  esp_driver_i2s
                    INCLUDE_DIRS "include")
