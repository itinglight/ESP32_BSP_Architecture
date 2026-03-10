# 正点原子 BSP 架构 最小系统
```
①	源文件路径，指本目录下的所有代码驱动
set(src_dirs
            KEY
            LCD
            LED
            SDMMC)
②	头文件路径，指本目录下的所有代码驱动
set(include_dirs
            KEY
            LCD
            LED
            SDMMC)
③	设置依赖库
set(requires
            driver
            esp_lcd
            esp_common
            fatfs)
④	注册组件到构建系统的函数
idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS 
${include_dirs} REQUIRES ${requires})
⑤	设置特定组件编译选项的函数
component_compile_options(-ffast-math -O3 -Wno-error=format=-Wno-format)
	-ffast-math: 允许编译器进行某些可能减少数学运算精度的优化，以提高性能。
	-O3: 这是一个优化级别选项，指示编译器尽可能地进行高级优化以生成更高效的代码。
	-Wno-error=format: 这将编译器关于格式字符串不匹配的警告从错误降级为警告。
	-Wno-format: 这将完全禁用关于格式字符串的警告。

```