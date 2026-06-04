
idf_component_register(SRCS "screens/ui_mainpage.c"
                            "screens/ui_musicpage.c"
                            "screens/ui_wifipage.c"
                            "screens/ui_gamepage.c"
                            "screens/ui_settingpage.c"
                            "screens/ui_weatherpage.c"
                            "screens/ui_aboutpage.c"
                            "ui.c"
                            "components/ui_comp_hook.c"
                            "ui_helpers.c"
                            "ui_events.c"
                            "images/ui_img_bkg_png.c"
                            "images/ui_img_yinlebofangqi_png.c"
                            "images/ui_img_wifi_png.c"
                            "images/ui_img_800651871.c"
                            "images/ui_img_youxitianchong_png.c"
                            "images/ui_img_tianqi_png.c"
                            "images/ui_img_guanyuwomen_png.c"
                            "images/ui_img_846420454.c"
                            "images/ui_img_musicbkg_png.c"
                            "images/ui_img_back_png.c"
                            "images/ui_img_fengmian_png.c"
                            "images/ui_img_shangyishou_png.c"
                            "images/ui_img_xiayishou_png.c"
                            "images/ui_img_xunhuan_png.c"
                            "images/ui_img_zanting_png.c"
                            "images/ui_img_yinleliebiao_png.c"
                            "fonts/ui_font_cn20.c"

                    INCLUDE_DIRS "." "screens" "fonts" "images" "components"
                    REQUIRES lvgl
)



