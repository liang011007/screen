SET(SOURCES ui_mainui.c
    ui.c
    ui_comp_hook.c
    ui_helpers.c
    ui_img_background_png.c
    fonts/ui_font_cn24.c)

add_library(ui ${SOURCES})
