#!/usr/bin/env python3
"""Adapt the F800 DRM driver to verified TF811 panel parameters and stock DSI table."""
from pathlib import Path
import argparse, difflib, struct
p=argparse.ArgumentParser()
p.add_argument('kernel',type=Path);p.add_argument('board',type=Path);p.add_argument('uboot',type=Path)
a=p.parse_args()
driver=a.kernel/'drivers/gpu/drm/f800/f800_drv.c'
original=driver.read_text()
s=original
def replace(old,new):
 global s
 if old not in s:raise RuntimeError('Expected source text missing: '+old[:100])
 s=s.replace(old,new,1)
replace('#include "rs702l_table.h"','#include "tf811_panel_table.h"')
replace('#define F800_W\t\t1024','#define F800_W\t\t480')
replace('#define F800_H\t\t600','#define F800_H\t\t854')
for old,new in (('PWM_PCCR67','PWM_PCCR1011'),('PWM_PCR6','PWM_PCR10'),('PWM_PPR6','PWM_PPR10')):
 s=s.replace(old,new)
replace('#define PWM_PCCR1011\t0x2c','#define PWM_PCCR1011\t0x34')
replace('#define PWM_PCR10\t0x1c0','#define PWM_PCR10\t0x240')
replace('#define PWM_PPR10\t0x1c4','#define PWM_PPR10\t0x244')
replace('readl(f->pwm + PWM_PCGR) | BIT(6)','readl(f->pwm + PWM_PCGR) | BIT(10)')
replace('readl(f->pwm + PWM_PER) | BIT(6)','readl(f->pwm + PWM_PER) | BIT(10)')
replace('.lcd_dclk_freq = 42, .lcd_x = F800_W, .lcd_y = F800_H,','.lcd_dclk_freq = 35, .lcd_x = F800_W, .lcd_y = F800_H,')
replace('.lcd_ht = 1344, .lcd_hbp = 136, .lcd_hspw = 24,','.lcd_ht = 565, .lcd_hbp = 40, .lcd_hspw = 5,')
replace('.lcd_vt = 635, .lcd_vbp = 21, .lcd_vspw = 2,','.lcd_vt = 1061, .lcd_vbp = 9, .lcd_vspw = 5,')
replace('.lcd_frm = 3, .lcd_width = 62, .lcd_height = 110,','.lcd_frm = 0, .lcd_width = 154, .lcd_height = 50,')
replace('DRM_MODE("1024x600", DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,\n\t\t 42000, 1024, 1184, 1208, 1344, 0, 600, 612, 614, 635, 0,','DRM_MODE("480x854", DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,\n\t\t 35000, 480, 525, 530, 565, 0, 854, 1052, 1057, 1061, 0,')
replace('\twritel(0x80000070, f->tcon + TCON0_OFF + 0x10);\t/* FRM ctl, as stock */','\t/* TF811 stock disables frame modulation (lcd_frm=0). */')
replace('ARRAY_SIZE(rs702l_init)','ARRAY_SIZE(tf811_panel_init)')
replace('const struct rs702l_rec *r = &rs702l_init[i];','const struct tf811_panel_rec *r = &tf811_panel_init[i];')
replace(' : 158;', ' : 55;')
replace('"f800-backlight"','"tf811-backlight"')
replace('{ .compatible = "f800,v837s-display" },','{ .compatible = "podofo,tf811-display" },\n\t{ .compatible = "f800,v837s-display" },')
# Table found in exact supplied U-Boot descriptor open-flow, address 0x42049de6.
blob=a.uboot.read_bytes()
records=[]
for i in range(120):
    row=blob[0x49de6+68*i:0x49de6+68*(i+1)]
    dtype,count,cmd=row[:3];delay=struct.unpack_from('<H',row,66)[0]
    if dtype==255 and count>100:break
    if not 1<=count<=64 or dtype!=cmd:raise RuntimeError('Unexpected panel-init record')
    records.append((cmd,row[3:3+count-1],delay))
else:raise RuntimeError('No terminator')
if len(records)!=25 or records[-2][0]!=0x11 or records[-1][0]!=0x29:raise RuntimeError('Unexpected table')
table=['/* TF811 WTL096601G03: exact DSI commands extracted from user-provided U-Boot. */',
       'struct tf811_panel_rec { u16 cmd; u8 cnt; u8 pl[63]; };',
       'static const struct tf811_panel_rec tf811_panel_init[] = {']
for cmd,payload,delay in records:
    table.append(f'\t{{ 0x{cmd:02x}, {len(payload)}, {{ '+', '.join(f'0x{x:02x}' for x in payload)+' } },')
    if delay:
        if delay>255:raise RuntimeError('delay too large')
        table.append(f'\t{{ 0xfffe, {delay}, {{ 0 }} }},')
table.extend(['\t{ 0xfffc, 0, { 0 } },','};',''])
table='\n'.join(table)
# Preserve upstream F800 base patch; generate distinct TF811 adaptation.
patch=''.join(difflib.unified_diff(original.splitlines(True),s.splitlines(True),
        fromfile='a/drivers/gpu/drm/f800/f800_drv.c',tofile='b/drivers/gpu/drm/f800/f800_drv.c'))
patch+=''.join(difflib.unified_diff([],table.splitlines(True),
        fromfile='/dev/null',tofile='b/drivers/gpu/drm/f800/tf811_panel_table.h'))
out=a.board/'patches/linux/0005-tf811-panel.patch'
out.write_text(patch,encoding='utf-8',newline='\n')
driver.write_text(s,encoding='utf-8',newline='\n')
driver.with_name('tf811_panel_table.h').write_text(table,encoding='utf-8',newline='\n')
print(f'Extracted {len(records)} panel commands; generated {out}')
