#include <pty.h>
#include <unistd.h>
#include <sys/wait.h>
#include <stdio.h>
#include <errno.h>
int main(void){
 int m,s,rc;
 if(openpty(&m,&s,NULL,NULL,NULL))return 2;
 int p=fork();
 if(!p){
  close(m);dup2(s,1);close(s);
  execl("/tmp/btbridge","btbridge","/tmp/cpbench_rf",NULL);_exit(127);
 }
 if(p<0)return 3;
 close(s);
 char b[512];ssize_t n;
 while((n=read(m,b,sizeof b))>0)if(write(1,b,n)!=n)break;
 close(m);
 return waitpid(p,&rc,0)==p&&WIFEXITED(rc)?WEXITSTATUS(rc):4;
}
