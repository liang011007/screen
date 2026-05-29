file(GLOB SRCS page/*.c)

idf_component_register(SRCS ${SRCS}
                    REQUIRES lvgl display_driver storage_driver
                    INCLUDE_DIRS "page")