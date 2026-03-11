#ifndef TOUCH_H
#define TOUCH_H

#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

// 触摸屏引脚定义 - 根据实际硬件修改
#define TOUCH_I2C_SCL           GPIO_NUM_10
#define TOUCH_I2C_SDA           GPIO_NUM_9
#define TOUCH_I2C_INT           GPIO_NUM_12  // 如果使用中断，修改为实际引脚
#define TOUCH_I2C_RST           GPIO_NUM_11  // 如果使用复位，修改为实际引脚

// I2C 总线配置
#define TOUCH_I2C_CLK_SPEED_HZ  400000

/**
 * @brief 初始化 CST816S 触摸驱动
 * 
 * @param touch_handle 触摸句柄指针，初始化成功后返回句柄
 */
void Touch_Init(esp_lcd_touch_handle_t *touch_handle);

#ifdef __cplusplus
}
#endif

#endif // TOUCH_H
