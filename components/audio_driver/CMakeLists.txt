idf_component_register(SRCS "audio_driver.c"
                    REQUIRES  esp_driver_i2s esp-audio-player esp-libhelix-mp3 esp_driver_gpio
                    INCLUDE_DIRS "include")
