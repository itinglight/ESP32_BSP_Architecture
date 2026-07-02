
set(UI_DIR ./ui)
file(GLOB_RECURSE UI_SRCS ${UI_DIR}/*.c ${UI_DIR}/*.cpp)
idf_component_register(SRCS "main.cpp"
	                             "apps/app_icons.c"
	                             "apps/audio_resource.cpp"
	                             "apps/system_api.cpp"
                             "apps/settings/settings_app.cpp"
                             "apps/calculator/calculator_app.cpp"
                             "apps/bluetooth/bluetooth_app.cpp"
                             "apps/audio/audio_app.cpp"
                             "apps/hearing_aid/hearing_aid_app.cpp"
                             "apps/decibel/decibel_app.cpp"
                             "apps/mic_test/mic_test_app.cpp"
                             "apps/flip_clock/flip_clock_app.cpp"
                             "apps/analog_clock/analog_clock_app.cpp"
                             "apps/led_color/led_color_app.cpp"
                             "apps/touch_gpio9/touch_gpio9_app.cpp"
                             "apps/rgb_music_clock/rgb_music_clock_app.cpp"
                             ${UI_SRCS}
                       PRIV_REQUIRES spi_flash BSP lvgl__lvgl espressif__esp-brookesia
                                     nvs_flash esp_netif esp_event esp_wifi lwip bt
                                     esp_http_server esp_http_client driver
                       INCLUDE_DIRS "." "apps" "apps/settings" "apps/calculator" "apps/bluetooth" "apps/audio" "apps/hearing_aid" "apps/decibel" "apps/mic_test" "apps/flip_clock" "apps/analog_clock" "apps/led_color" "apps/touch_gpio9" "apps/rgb_music_clock" "ui")
add_compile_definitions(LV_LVGL_H_INCLUDE_SIMPLE)
