
set(UI_DIR ./ui)
file(GLOB_RECURSE UI_SRCS ${UI_DIR}/*.c ${UI_DIR}/*.cpp) 
idf_component_register(SRCS "main.cpp" ${UI_SRCS}
                       PRIV_REQUIRES spi_flash BSP lvgl__lvgl espressif__esp-brookesia
                       INCLUDE_DIRS "ui")
add_compile_definitions(LV_LVGL_H_INCLUDE_SIMPLE)