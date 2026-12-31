#include "rpi_aa_identity.h"
#include <assert.h>
#include <stdio.h>
int main(int argc, char **argv) {
    assert(argc==3); char name[64];
    rpi_aa_identity_at(name,sizeof name,argv[1],"/nonexistent"); assert(!strcmp(name,"AAHU-6D51"));
    rpi_aa_identity_at(name,sizeof name,argv[1],argv[2]); assert(!strcmp(name,"AAHU-1234"));
    rpi_aa_identity_at(name,sizeof name,"/nonexistent","/nonexistent"); assert(!strcmp(name,"AAHU-RPI3"));
    puts("AA identity PASS"); return 0;
}
