path = 'components/BSP/LCD/lcd.h'
with open(path, 'r') as f:
    content = f.read()

# 1. 提升 SPI 时钟频率：40MHz -> 80MHz
content = content.replace(
    '#define EXAMPLE_LCD_PIXEL_CLOCK_HZ     (40 * 1000 * 1000)',
    '#define EXAMPLE_LCD_PIXEL_CLOCK_HZ     (80 * 1000 * 1000)  // 提升到 80MHz 以提高 FPS'
)

# 2. 增加绘图缓冲区：60 行 -> 120 行（减少传输次数）
content = content.replace(
    '#define EXAMPLE_LVGL_DRAW_BUF_LINES    60',
    '#define EXAMPLE_LVGL_DRAW_BUF_LINES    120  // 增加缓冲区以减少传输次数，提高 FPS'
)

with open(path, 'w') as f:
    f.write(content)

print("✅ FPS 优化配置完成")
print("   - SPI 时钟: 40MHz → 80MHz")
print("   - 缓冲区行数: 60 → 120")
print("   预计 FPS 可从 9-10 提升到 30-45 帧")
