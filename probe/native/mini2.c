/* isolate double_it: verify HtoD first, then launch, then read back */
#include <stdio.h>
#include <string.h>
#include <dlfcn.h>
#include "ptx/ptx_blob.h"
typedef int R; typedef void* V; typedef unsigned long long P;
static void *l; static void *f(const char*n){void*p=dlsym(l,n); if(!p)printf("MISS %s\n",n); return p;}
int main(void){
  R(*init)(unsigned); R(*ctxc)(V*,unsigned,int); R(*modl)(V*,const void*,unsigned,V*,V*);
  R(*modf)(V*,V,const char*); R(*mall)(P*,size_t); R(*h2d)(P,const void*,size_t);
  R(*d2h)(void*,P,size_t); R(*launch)(V,unsigned,unsigned,unsigned,unsigned,unsigned,unsigned,unsigned,V,void**,void**);
  R(*sync)(void); R(*errs)(R,const char**);
  enum {N=1024};
  static float in[N], out[N], chk[N];
  V ctx=NULL,md=NULL,k=NULL; P din=0,dout=0; void*args[3]; int n=N,i,bad=0; const char*e="";
  l=dlopen("libcuda.so.1",RTLD_NOW);
  init=f("cuInit"); ctxc=f("cuCtxCreate_v2"); modl=f("cuModuleLoadDataEx"); modf=f("cuModuleGetFunction");
  mall=f("cuMemAlloc_v2"); h2d=f("cuMemcpyHtoD_v2"); d2h=f("cuMemcpyDtoH_v2"); launch=f("cuLaunchKernel");
  sync=f("cuCtxSynchronize"); errs=f("cuGetErrorString");
  init(0); ctxc(&ctx,0,0);
  modl(&md,test_ptx,0,NULL,NULL); modf(&k,md,"double_it");
  mall(&din,N*4); mall(&dout,N*4);
  for(i=0;i<N;i++) in[i]=(float)i;
  printf("h2d=%d\n", h2d(din,in,N*4));
  memset(chk,0,sizeof(chk));
  printf("d2h(in roundtrip)=%d chk[0]=%f chk[1023]=%f\n", d2h(chk,din,N*4), chk[0], chk[1023]);
  args[0]=&din; args[1]=&dout; args[2]=&n;
  R r=launch(k,N/64,1,1,64,1,1,0,NULL,args,NULL); printf("launch=%d\n",r);
  if(r&&errs){errs(r,&e);printf("  err=%s\n",e);}
  printf("sync=%d\n",sync());
  memset(out,0,sizeof(out));
  printf("d2h(out)=%d\n", d2h(out,dout,N*4));
  for(i=0;i<N;i++) if(out[i]!=(float)i*2.0f+1.0f) bad++;
  printf("out[0]=%f out[1]=%f out[1023]=%f  bad=%d\n", out[0],out[1],out[1023],bad);
  printf("RESULT: %s\n", bad?"FAIL":"PASS");
  return bad?2:0;
}
