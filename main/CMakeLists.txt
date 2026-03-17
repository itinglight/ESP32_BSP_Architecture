
set(UI_DIR ./ui)
file(GLOB_RECURSE UI_SRCS ${UI_DIR}/*.c ${UI_DIR}/*.cpp)
idf_component_register(SRCS "main.cpp"
                             "apps/settings/settings_app.cpp"
                             "apps/calculator/calculator_app.cpp"
                             ${UI_SRCS}
                       PRIV_REQUIRES spi_flash BSP lvgl__lvgl espressif__esp-brookesia
                                     nvs_flash esp_netif esp_event esp_wifi lwip
                       INCLUDE_DIRS "." "apps/settings" "apps/calculator" "ui")
add_compile_definitions(LV_LVGL_H_INCLUDE_SIMPLE)