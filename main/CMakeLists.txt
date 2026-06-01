idf_component_register(SRCS "main.c"
                    INCLUDE_DIRS "."
                    REQUIRES display_driver storage_driver ui audio_driver spiffs
)

# SPIFFS 分区镜像 — 构建时自动生成，烧录时随项目一起写入
#spiffs_create_partition_image(storage ../spiffs FLASH_IN_PROJECT)

