
set(src_dirs
            LED
            LCD
            Touch)
set(include_dirs
            LED
            LCD
            Touch)

set(requires
            driver esp_timer esp_lcd esp_lcd_st77916 esp_lcd_touch_cst816s)

idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS 
${include_dirs} REQUIRES ${requires})

component_compile_options(-ffast-math -O3 -Wno-error=format=-Wno-format)
