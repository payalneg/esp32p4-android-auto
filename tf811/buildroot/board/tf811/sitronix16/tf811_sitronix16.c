// SPDX-License-Identifier: GPL-2.0-only
/* TF811 Sitronix 16-bit-addressed touch IC, detected at 0x55.
 * Protocol: 0x0005 big-endian resolution, 0x0009 contacts, 0x0010 report,
 * 7-byte coordinates from 0x0014. Reference: espp/st7123touch protocol map.
 */
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/delay.h>
#include <linux/of.h>
#include <linux/unaligned.h>
struct tf811_touch { struct i2c_client *client; struct input_dev *input; struct touchscreen_properties prop; unsigned int count; u16 xres,yres; };
static int read16(struct i2c_client *c, u16 reg, u8 *buf, int n)
{
 u8 a[2]={reg>>8,reg}; struct i2c_msg m[2]={{.addr=c->addr,.len=2,.buf=a},{.addr=c->addr,.flags=I2C_M_RD,.len=n,.buf=buf}};
 int rc=i2c_transfer(c->adapter,m,2); return rc==2?0:(rc<0?rc:-EIO);
}
static irqreturn_t tf811_irq(int irq, void *arg)
{
 struct tf811_touch *t=arg; u8 buf[4+7*10]; int i,rc;
 rc=read16(t->client,0x0010,buf,4+7*t->count);
 if(rc) { dev_err_ratelimited(&t->client->dev,"touch read: %d\n",rc); return IRQ_HANDLED; }
 for(i=0;i<t->count;i++) {
  u8 *b=buf+4+7*i; unsigned int x=((b[0]&0x3f)<<8)|b[1],y=get_unaligned_be16(b+2); bool active=(b[0]&0x80)&&x<t->xres&&y<t->yres;
  input_mt_slot(t->input,i); input_mt_report_slot_state(t->input,MT_TOOL_FINGER,active);
  if(active){ touchscreen_report_pos(t->input,&t->prop,x,y,true); input_report_abs(t->input,ABS_MT_TOUCH_MAJOR,b[4]); input_report_abs(t->input,ABS_MT_PRESSURE,b[5]); }
 }
 input_mt_sync_frame(t->input); input_sync(t->input); return IRQ_HANDLED;
}
static int tf811_probe(struct i2c_client *c)
{
 struct device *dev=&c->dev; struct tf811_touch *t; struct gpio_desc *reset; u8 res[4],n,fw,rev[4],id; int rc;
 if(!c->irq) return -EINVAL;
 t=devm_kzalloc(dev,sizeof(*t),GFP_KERNEL); if(!t)return -ENOMEM; t->client=c;
 reset=devm_gpiod_get_optional(dev,NULL,GPIOD_OUT_HIGH); if(IS_ERR(reset))return dev_err_probe(dev,PTR_ERR(reset),"reset GPIO\n");
 if(reset){msleep(30);gpiod_set_value_cansleep(reset,0);msleep(300);}
 if((rc=read16(c,0,&fw,1))||(rc=read16(c,5,res,4))||(rc=read16(c,9,&n,1))||(rc=read16(c,0x0c,rev,4))||(rc=read16(c,0xf4,&id,1)))return dev_err_probe(dev,rc,"read ID/resolution\n");
 t->xres=get_unaligned_be16(res); t->yres=get_unaligned_be16(res+2); t->count=n;
 if(t->xres<2||t->yres<2||t->xres>4096||t->yres>4096||n<1||n>10)return dev_err_probe(dev,-ENODEV,"invalid resolution/contact count\n");
 t->input=devm_input_allocate_device(dev); if(!t->input)return -ENOMEM;
 t->input->name="Sitronix TF811 16-bit touchscreen"; t->input->id.bustype=BUS_I2C;
 input_set_abs_params(t->input,ABS_MT_POSITION_X,0,t->xres-1,0,0); input_set_abs_params(t->input,ABS_MT_POSITION_Y,0,t->yres-1,0,0);
 input_set_abs_params(t->input,ABS_MT_TOUCH_MAJOR,0,255,0,0); input_set_abs_params(t->input,ABS_MT_PRESSURE,0,255,0,0);
 touchscreen_parse_properties(t->input,true,&t->prop);
 rc=input_mt_init_slots(t->input,n,INPUT_MT_DIRECT|INPUT_MT_DROP_UNUSED); if(rc)return rc;
 rc=input_register_device(t->input); if(rc)return rc;
 dev_info(dev,"Sitronix ID %02x FW %02x rev %*ph, %ux%u %u touches\n",id,fw,4,rev,t->xres,t->yres,n);
 return devm_request_threaded_irq(dev,c->irq,NULL,tf811_irq,IRQF_ONESHOT,"tf811-sitronix16",t);
}
static const struct of_device_id ids[]={{.compatible="podofo,tf811-sitronix16"},{.compatible="sitronix,st1633"},{}};
MODULE_DEVICE_TABLE(of,ids);
static struct i2c_driver drv={.driver={.name="tf811-sitronix16",.of_match_table=ids},.probe=tf811_probe};
module_i2c_driver(drv);
MODULE_LICENSE("GPL"); MODULE_DESCRIPTION("TF811 Sitronix 16-bit touch input driver");
