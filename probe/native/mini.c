/* isolate: does HtoD/DtoH work, and does a trivial kernel write? */
#include <stdio.h>
#include <dlfcn.h>
#include "ptx/sentinel_blob.h"
typedef int R; typedef void* V; typedef unsigned long long P;
static void *l; static void *f(const char*n){void*p=dlsym(l,n); if(!p)printf("MISS %s\n",n); return p;}
int main(void){
  R(*init)(unsigned); R(*ctxc)(V*,unsigned,int); R(*modl)(V*,const void*,unsigned,V*,V*);
  R(*modf)(V*,V,const char*); R(*mall)(P*,size_t); R(*h2d)(P,const void*,size_t);
  R(*d2h)(void*,P,size_t); R(*launch)(V,unsigned,unsigned,unsigned,unsigned,unsigned,unsigned,unsigned,V,void**,void**);
  R(*sync)(void); R(*errs)(R,const char**);
  V ctx=NULL,md=NULL,k=NULL; P din=0,dout=0; float in[8],out[8]; void*args[2];
  int n=8,i,bad=0; const char*e="";
  l=dlopen("libcuda.so.1",RTLD_NOW);
  init=f("cuInit"); ctxc=f("cuCtxCreate_v2"); modl=f("cuModuleLoadDataEx"); modf=f("cuModuleGetFunction");
  mall=f("cuMemAlloc_v2"); h2d=f("cuMemcpyHtoD_v2"); d2h=f("cuMemcpyDtoH_v2"); launch=f("cuLaunchKernel");
  sync=f("cuCtxSynchronize"); errs=f("cuGetErrorString");
  init(0); printf("ctx=%d\n",ctxc(&ctx,0,0));
  printf("mod=%d\n",modl(&md,sentinel_ptx,0,NULL,NULL));
  printf("fun=%d\n",modf(&k,md,"sentinel"));
  printf("alloc in=%d out=%d\n",mall(&din,32),mall(&dout,32));
  for(i=0;i<8;i++){in[i]=(float)i;out[i]=-7.0f;}
  printf("h2d=%d\n",h2d(din,in,32));
  for(i=0;i<8;i++)out[i]=-1.0f;
  printf("d2h(roundtrip)=%d vals=%f,%f\n",d2h(out,din,32),out[0],out[7]);
  args[0]=&dout;args[1]=&n;
  R r=launch(k,1,1,1,8,1,1,0,NULL,args,NULL); printf("launch=%d\n",r);
  if(r&&errs){errs(r,&e);printf("  err=%s\n",e);}
  printf("sync=%d\n",sync());
  d2h(out,dout,32);
  for(i=0;i<8;i++){printf(" out[%d]=%f\n",i,out[i]); if(out[i]!=42.0f)bad++;}
  printf("RESULT: %s\n",bad?"FAIL":"PASS");
  return bad?2:0;
}
