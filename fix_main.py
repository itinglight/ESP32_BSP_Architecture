path = 'main/main.cpp'
with open(path, 'r') as f:
    content = f.read()

# 1. 修复第 56 行：last_last_frame_count -> last_frame_count
content = content.replace(
    'static uint32_t last_last_frame_count = g_frame_count;',
    'static uint32_t last_frame_count = 0;'
)

# 2. 修复第 65 行：FPS 计算公式括号问题
content = content.replace(
    'uint32_t fps = ((g_frame_count - last_frame_count * configTICK_RATE_HZ) / tick_diff;',
    'uint32_t fps = ((g_frame_count - last_frame_count) * configTICK_RATE_HZ) / tick_diff;'
)

# 3. 修复第 139 行：g_// 语法错误
content = content.replace(
    'g_// lv_draw_sw_rgb565_swap(px_map, w*h);',
    'g_frame_count++;\n    lv_draw_sw_rgb565_swap(px_map, w*h);'
)

with open(path, 'w') as f:
    f.write(content)

print("✅ main.cpp 编译错误已修复")
