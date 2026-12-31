from pathlib import Path
import tempfile,subprocess
def test():
    f=Path("tf811/dashboard-overlay/rpi3a/app/rpi_settings.c").read_text()
    fn=f[f.index("static void apply_backlight("):]
    fn=fn[:fn.index("\n}")+2]
    with tempfile.TemporaryDirectory() as td:
        d=Path(td)
        code="""#include <stdio.h>
#include <stdint.h>
#include <string.h>
int s_last_backlight_pct=-1;
int discover_backlight(char *path,size_t cap,int *max){*max=128;strcpy(path,"brightness");return 1;}
"""+fn+"""
int main(void){
 for(int i=0;i<=100;i++){apply_backlight(i);int v=0;FILE *in=fopen("brightness","r");if(!in||fscanf(in,"%d",&v)!=1)return 1;fclose(in);printf("%d\\n",v);}
}
"""
        (d/'test.c').write_text(code)
        subprocess.run(['gcc','test.c','-o','test'],cwd=d,check=True)
        vals=list(map(int,subprocess.check_output(['./test'],cwd=d,stderr=subprocess.DEVNULL).split()))
        script=Path('tf811/tools/S01backlight').read_text().replace('/sys/class/backlight/tf811-backlight',td).replace('/vescfs/settings.conf',td+'/settings.conf')
        (d/'max_brightness').write_text('128')
        for i,v in enumerate(vals):
            (d/'settings.conf').write_text(f'brightness={i}\n')
            (d/'brightness').write_text('-1')
            subprocess.run(['sh','-c',script,'init','start'],cwd=d,stdout=subprocess.DEVNULL,check=True)
            assert int((d/'brightness').read_text())==v==max(1,(128*i+50)//100)
        print('101 levels identical:',[(x,vals[x]) for x in [0,5,39,50,57,100]])
test()
