/* SNOWBRIDGE_GL_TRACE=1: cumulative per-opcode count / bytes / time, summarised on stderr every 3 s while traffic flows. */
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <pthread.h>
static int SBTraceEnabled(void){static int v=-1;if(v<0){const char *e=getenv("SNOWBRIDGE_GL_TRACE");v=e&&*e&&*e!='0';}return v;}
static uint64_t SBTraceNow(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec;}
#define SB_TRACE_SLOTS 1100
static struct { uint64_t n,bytes,ns,max_ns; } sb_trace_tab[SB_TRACE_SLOTS];
static pthread_mutex_t sb_trace_lock=PTHREAD_MUTEX_INITIALIZER;
static uint64_t sb_trace_last;
static unsigned SBTraceSlot(uint32_t op){return op>=0x10000u&&op<0x10000u+0x100u?(op-0x10000u)+1000u:op<1000u?op:SB_TRACE_SLOTS-1;}
void SBIOSurfaceStatsString(char *buf,size_t n);
static void SBTraceSummary(uint64_t now)
{
    {char st[200];SBIOSurfaceStatsString(st,sizeof st);fprintf(stderr,"snowbridge-gl: %s\n",st);}
    fprintf(stderr,"snowbridge-gl: trace (top by time, last 3 s window cumulative)\n");
    for(int pick=0;pick<8;++pick){
        unsigned best=SB_TRACE_SLOTS;uint64_t bt=0;
        for(unsigned i=0;i<SB_TRACE_SLOTS;++i)if(sb_trace_tab[i].ns>bt){bt=sb_trace_tab[i].ns;best=i;}
        if(best==SB_TRACE_SLOTS)break;
        fprintf(stderr,"   %s%u: n=%llu bytes=%llu total=%.1f ms avg=%.1f us max=%.1f us\n",best>=1000&&best<1256?"DG_0x10000+":"DG_OP_",
            best>=1000&&best<1256?best-1000:best,(unsigned long long)sb_trace_tab[best].n,(unsigned long long)sb_trace_tab[best].bytes,
            sb_trace_tab[best].ns/1e6,sb_trace_tab[best].ns/1e3/(double)sb_trace_tab[best].n,sb_trace_tab[best].max_ns/1e3);
        sb_trace_tab[best].ns=0;      /* one-shot ordering: consumed below */
        sb_trace_tab[best].max_ns=sb_trace_tab[best].max_ns;
    }
    for(unsigned i=0;i<SB_TRACE_SLOTS;++i){sb_trace_tab[i].n=0;sb_trace_tab[i].bytes=0;sb_trace_tab[i].ns=0;sb_trace_tab[i].max_ns=0;}
    sb_trace_last=now;
}
static void SBTraceRecord(uint32_t op,uint32_t bytes,uint64_t ns)
{
    pthread_mutex_lock(&sb_trace_lock);
    unsigned i=SBTraceSlot(op);
    sb_trace_tab[i].n++;sb_trace_tab[i].bytes+=bytes;sb_trace_tab[i].ns+=ns;if(ns>sb_trace_tab[i].max_ns)sb_trace_tab[i].max_ns=ns;
    uint64_t now=SBTraceNow();if(!sb_trace_last)sb_trace_last=now;
    if(now-sb_trace_last>3000000000ull)SBTraceSummary(now);
    pthread_mutex_unlock(&sb_trace_lock);
}
