import sys
path = 'main/main.cpp'
with open(path, 'r') as f: c = f.read()

if 'g_frame_count' not in c:
    m = 'static lv_display_t *lvgl_display'
    c = c.replace(m, 'static volatile uint32_t g_frame_count=0; extern "C" void lv_draw_sw_rgb565_swap(void*,uint32_t);
' + m)

sig = 'px16[i] = (px16[i] >> 8)'
if sig in c:
    start = c.rfind('for (int i = 0;', 0, c.find(sig))
    end = c.find('}', c.find(sig)) + 1
    c = c[:start] + 'g_frame_count++; lv_draw_sw_rgb565_swap(px_map, w*h);' + c[end:]

if 'frame_count++;' in c: c = c.replace('frame_count++;', '//')
c = c.replace('static uint32_t frame_count = 0;', 'static uint32_t last_frame_count = 0;')
c = c.replace('frame_count = 0;', 'last_frame_count = g_frame_count;')
c = c.replace('fps = (frame_count', 'fps = ((g_frame_count - last_frame_count')

with open(path, 'w') as f: f.write(c)
