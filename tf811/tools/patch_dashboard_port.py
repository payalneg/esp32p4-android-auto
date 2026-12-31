from pathlib import Path
r=Path.home()/'tf811-work/dashboard-port'; app=r/'rpi3a/app'
# Existing Raspberry Pi application is reused without editing the user's repository.
p=app/'Makefile'; s=p.read_text(); assert '-march=armv8-a+crc -mtune=cortex-a53' in s
s=s.replace('-march=armv8-a+crc -mtune=cortex-a53','-march=armv7-a -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard -ffunction-sections -fdata-sections -DTF811_PORT=1')
s=s.replace(')-rpi',')-tf811'); s=s.replace('LDFLAGS := -lm -lpthread -lpng -lz','CFLAGS += -I/home/payal/tf811-work/arm-libs/install/include\nLDFLAGS := -static -Wl,--gc-sections -L/home/payal/tf811-work/arm-libs/install/lib -lm -lpthread -lpng -lz'); p.write_text(s)
p=app/'rpi_fbdev.c'; s=p.read_text()
s=s.replace('static uint32_t s_line_len = 3200;','''static uint32_t s_line_len = 3200;
static uint32_t s_phys_w, s_phys_h, s_xoffset, s_yoffset;
static bool s_portrait;
static struct fb_var_screeninfo s_vinfo;
static uint32_t pack_channel(unsigned x, struct fb_bitfield f) {
    if (!f.length || f.length > 8 || f.offset + f.length > 32 || f.msb_right) return 0;
    return ((x*((1u<<f.length)-1u)+127u)/255u)<<f.offset;
}''')
s=s.replace('s_rgb565_lut[px] = 0xFF000000U | (r << 16) | (g << 8) | b;','s_rgb565_lut[px] = pack_channel(r,s_vinfo.red) | pack_channel(g,s_vinfo.green) | pack_channel(b,s_vinfo.blue) | pack_channel(255,s_vinfo.transp);')
s=s.replace('s_xres     = vinfo.xres;\n    s_yres     = vinfo.yres;','''s_phys_w = vinfo.xres;
    s_phys_h = vinfo.yres;
    s_xoffset = vinfo.xoffset;
    s_yoffset = vinfo.yoffset;
    s_vinfo = vinfo;
    s_portrait = s_phys_h > s_phys_w;
    s_xres = 800;
    s_yres = 480;''')
s=s.replace('fb_path, s_xres, s_yres, s_bpp, s_line_len, s_fb_size);','fb_path, s_phys_w, s_phys_h, s_bpp, s_line_len, s_fb_size);')
s=s.replace('if (s_bpp != 32) {','if (s_bpp != 32 || (s_portrait ? (s_phys_w < 480 || s_phys_h < 800) : (s_phys_w < 800 || s_phys_h < 480)) || (uint64_t)(s_xoffset+s_phys_w)*4>s_line_len || (uint64_t)(s_yoffset+s_phys_h-1)*s_line_len+(uint64_t)(s_xoffset+s_phys_w)*4>s_fb_size) {')
s=s.replace('fprintf(stderr, "rpi_fbdev: expected 32 bpp framebuffer, got %u\\n", s_bpp);','fprintf(stderr, "TF811 fbdev: unsupported geometry or pixel format (%u bpp)\\n", s_bpp);')
start=s.index('        bool flip = s_flip;\n'); end=s.index('\n    }\n\n    if (lv_disp_flush_is_last',start)
s=s[:start]+'''        bool flip = s_flip;
        unsigned ox=(s_phys_w-(s_portrait?480:800))/2;
        unsigned oy=(s_phys_h-(s_portrait?800:480))/2;
        for (int32_t y=y1; y<=y2; y++) {
            for (int32_t i=0; i<copy_w; i++) {
                unsigned lx=(unsigned)(x1+i), ly=(unsigned)y;
                if (flip) { lx=799-lx; ly=479-ly; }
                unsigned px=ox+(s_portrait?479-ly:lx);
                unsigned py=oy+(s_portrait?lx:ly);
                uint32_t *dst=(uint32_t*)(s_fb_mem+(size_t)(py+s_yoffset)*s_line_len)+(px+s_xoffset);
                *dst=s_rgb565_lut[src[i].full];
            }
            src+=act_w;
        }'''+s[end:]
s=s.replace('size_t px_count = (size_t)s_xres * (size_t)s_yres;', 'size_t px_count = (size_t)s_xres * 48u; /* 64 MiB RAM: strip buffers */')
s=s.replace('init_rgb565_lut();\n    return true;', 'init_rgb565_lut();\n    ioctl(s_fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);\n    return true;')
p.write_text(s)
p=app/'rpi_evdev.c';s=p.read_text(); s=s.replace('strstr(name, "Touch") != NULL)', 'strstr(name, "Touch") != NULL || strstr(name, "sitronix") != NULL || strstr(name, "Sitronix") != NULL)');p.write_text(s)
p=r/'main/nav_tiles.h';s=p.read_text(); s=s.replace('#ifdef RPI3A_PORT\n#define NAV_TILE_SLOTS 512','#if defined(TF811_PORT)\n#define NAV_TILE_SLOTS 32\n#elif defined(RPI3A_PORT)\n#define NAV_TILE_SLOTS 512');p.write_text(s)
p=app/'main.c';s=p.read_text();s=s.replace('    rpi_settings_start_autosave();','    #ifndef TF811_PORT\n    rpi_settings_start_autosave();').replace('    speed_sensor_init();','    speed_sensor_init();\n    #endif');s=s.replace('            rpi_ota_confirm_boot();','            #ifndef TF811_PORT\n            rpi_ota_confirm_boot();\n            #endif');s=s.replace('    rpi_http_stop();','    #ifndef TF811_PORT\n    rpi_http_stop();').replace('    rpi_settings_save_now();','    rpi_settings_save_now();\n    #endif');p.write_text(s)
print('TF811 port adaptations complete')
