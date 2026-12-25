
#include "pk.h"
#include <time.h>
int g_checks, g_fail;
static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec + t.tv_nsec*1e-9; }
int main(int argc,char**argv){
  struct W w; if (w_open(&w, argv[1]) || w_hello(&w)) return 2;
  uint32_t c = w_create(&w,0,24,0,0,0); w_resize(&w,c,64,64);
  uint32_t b = w_gen1(&w,c,DG_OP_gen_buffers); w_op(&w,c,DG_OP_bind_buffer,0x8892,b,0,0);
  int sizes[] = {4096, 65536, 1<<20}; 
  for (int k=0;k<3;++k){ double t0=now(); int N=2000;
    for(int i=0;i<N;++i){ struct pk q; pk_init(&q); q.a[0]=0x8892; q.a[1]=sizes[k]; q.a[2]=0; q.a[3]=0x88E0; pk_send(&w,DG_OP_buffer_data,c,0,&q,NULL); }
    w_call(&w,c,DG_ERROR,0,0,0,0); double t1=now();
    printf("buffer_data(NULL) %d bytes: %.1f us each (failed=%d)\n",sizes[k],(t1-t0)/N*1e6,w.failed); }
  w_close(&w); return 0; }
