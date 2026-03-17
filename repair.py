path = 'main/main.cpp'
with open(path, 'r') as f: lines = f.readlines()

new_lines = []
for line in lines:
    if 'g_//' in line or 'g_frame_count++;' in line and 'swap' in line:
        new_lines.append('    g_frame_count++;
')
        new_lines.append('    lv_draw_sw_rgb565_swap(px_map, w*h);
')
    elif 'uint32_t fps =' in line and 'g_frame_count' in line:
        new_lines.append('        uint32_t fps = ((g_frame_count - last_frame_count) * configTICK_RATE_HZ) / tick_diff;
')
    elif 'static uint32_t frame_count = 0;' in line:
        new_lines.append('    static uint32_t last_frame_count = 0;
')
    elif 'frame_count = 0;' in line:
        new_lines.append('        last_frame_count = g_frame_count;
')
    # Fix missing declaration of g_frame_count if needed
    # But header injection likely worked partially
    else:
        new_lines.append(line)

# Check if header missing
if not any('volatile uint32_t g_frame_count' in l for l in new_lines):
    # Insert after include
    for i, l in enumerate(new_lines):
        if 'static lv_display_t' in l:
            new_lines.insert(i, 'static volatile uint32_t g_frame_count = 0;
extern "C" void lv_draw_sw_rgb565_swap(void * buf, uint32_t buf_size_px);
')
            break

with open(path, 'w') as f: f.writelines(new_lines)
