/* Bounded blocking byte streams for the SAME native GL interpreter inside
 * QEMU. Preserve partial I/O and lifetime/cancellation, without socket syscalls,
 * process hops, file backing, a spin loop or unbounded queued pixel replies.
 * No caller pointer is retained after an I/O callback returns. */
#include "passthrough-opengl-memory-stream.h"
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
#define DG_MEMORY_RING_BYTES (256u*1024u)
#define DG_MEMORY_STREAM_LIMIT 128u /* Same bound as the research device. */
struct DGMemoryRing {
    size_t first,used;
    /* A large transfer can be consumed straight from its producer's
     * allocation. The writer stays blocked, retaining these vectors, until
     * consumed or cancelled. No pointer survives the write callback. */
    const struct iovec *borrowed;
    int borrowed_index;
    size_t borrowed_offset,borrowed_remaining;
    unsigned char bytes[DG_MEMORY_RING_BYTES];
};
struct DGMemoryStream {
    pthread_mutex_t lock;
    pthread_cond_t readable[2],writable[2];
    struct DGMemoryRing ring[2];
    unsigned refs,closed,cancelled,client_closed,worker_finished;
    unsigned server_blocked_reading,server_blocked_writing,slow_logged;   /* SnowBridge: server-side wait state, see DGMemoryVectorIO */
    DGMemoryWorker worker;
};
static pthread_mutex_t dg_memory_count_lock=PTHREAD_MUTEX_INITIALIZER;
static unsigned dg_memory_count;
unsigned DGMemoryStreamLiveCount(void)
{
    pthread_mutex_lock(&dg_memory_count_lock);unsigned n=dg_memory_count;
    pthread_mutex_unlock(&dg_memory_count_lock);return n;
}
static void DGMemoryDestroy(struct DGMemoryStream *s)
{
    for(unsigned i=0;i<2;++i){pthread_cond_destroy(&s->readable[i]);pthread_cond_destroy(&s->writable[i]);}
    pthread_mutex_destroy(&s->lock);free(s);
    pthread_mutex_lock(&dg_memory_count_lock);--dg_memory_count;
    pthread_mutex_unlock(&dg_memory_count_lock);
}
static void DGMemoryWake(struct DGMemoryStream *s)
{
    for(unsigned i=0;i<2;++i){pthread_cond_broadcast(&s->readable[i]);pthread_cond_broadcast(&s->writable[i]);}
}
static void *DGMemoryRun(void *opaque)
{
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE,0);
    struct DGMemoryStream *s=opaque;s->worker(s);
    pthread_mutex_lock(&s->lock);s->closed=s->worker_finished=1;DGMemoryWake(s);
    unsigned destroy=!--s->refs;pthread_mutex_unlock(&s->lock);
    if(destroy)DGMemoryDestroy(s);return NULL;
}
struct DGMemoryStream *DGMemoryStreamOpen(DGMemoryWorker worker)
{
    if(!worker){errno=EINVAL;return NULL;}
    pthread_mutex_lock(&dg_memory_count_lock);
    if(dg_memory_count==DG_MEMORY_STREAM_LIMIT){pthread_mutex_unlock(&dg_memory_count_lock);errno=EMFILE;return NULL;}
    ++dg_memory_count;pthread_mutex_unlock(&dg_memory_count_lock);
    struct DGMemoryStream *s=calloc(1,sizeof(*s));int error=ENOMEM;
    unsigned mutex_ready=0,conditions=0;pthread_attr_t attr;int attr_ready=0;
    if(!s)goto fail;
    error=pthread_mutex_init(&s->lock,NULL);if(error)goto fail;mutex_ready=1;
    for(unsigned i=0;i<2;++i){
        error=pthread_cond_init(&s->readable[i],NULL);if(error)goto fail;++conditions;
        error=pthread_cond_init(&s->writable[i],NULL);if(error)goto fail;++conditions;
    }
    s->refs=2;s->worker=worker;
    error=pthread_attr_init(&attr);if(error)goto fail;attr_ready=1;
    error=pthread_attr_setdetachstate(&attr,PTHREAD_CREATE_DETACHED);if(error)goto fail;
    pthread_t thread;error=pthread_create(&thread,&attr,DGMemoryRun,s);
    pthread_attr_destroy(&attr);attr_ready=0;
    if(!error)return s;
fail:
    if(attr_ready)pthread_attr_destroy(&attr);
    if(s){
        while(conditions){--conditions;unsigned i=conditions/2;
            pthread_cond_destroy((conditions&1)?&s->writable[i]:&s->readable[i]);}
        if(mutex_ready)pthread_mutex_destroy(&s->lock);free(s);
    }
    pthread_mutex_lock(&dg_memory_count_lock);--dg_memory_count;
    pthread_mutex_unlock(&dg_memory_count_lock);errno=error;return NULL;
}
#ifdef __linux__
#include <time.h>
#include <stdio.h>
/* SnowBridge: the CLIENT side of a stream is a QEMU vCPU thread.  A guest that leaves an exchange half-finished (partial request,
 * a read without a request, a second request while one is outstanding ...) must not wedge that vCPU for ever (the guest kernel then
 * panics in pmap_flush_tlbs: a CPU that does not answer IPIs).  But a legitimately long command (glFinish, clFinish on a 60 s kernel,
 * shader compile) must never be cut short.  So a client wait is cancelled ONLY when it is provably a deadlock: the client waits for
 * reply bytes while the executor is idle waiting for request bytes and no request is in flight (or both sides are blocked writing).
 * While the executor is executing, the client waits indefinitely (logged once after 1 s).  The deadlock must persist for
 * SNOWBRIDGE_GL_IO_TIMEOUT_MS (default 2000, 0 = never cancel).  On cancel: stream cancelled (worker exits), call fails with ETIMEDOUT. */
static long dg_io_timeout_ms(void){static long v=-2;if(v==-2){const char *e=getenv("SNOWBRIDGE_GL_IO_TIMEOUT_MS");v=e?atol(e):2000;}return v;}
static int DGMemoryWaitX(struct DGMemoryStream *s,pthread_cond_t *cond,int server,int writing)
{
    if(server){
        unsigned *flag=writing?&s->server_blocked_writing:&s->server_blocked_reading;
        ++*flag;if(!writing)pthread_cond_broadcast(&s->writable[0]);   /* a client waiting to write a large request can proceed now */
        int e=pthread_cond_wait(cond,&s->lock);--*flag;return e;
    }
    long ms=dg_io_timeout_ms();if(ms<=0)return pthread_cond_wait(cond,&s->lock);
    struct timespec dl;clock_gettime(CLOCK_REALTIME,&dl);
    long slice=ms<1000?ms:1000;                                    /* re-evaluate at least once per second */
    dl.tv_sec+=slice/1000;dl.tv_nsec+=(slice%1000)*1000000L;if(dl.tv_nsec>=1000000000L){dl.tv_sec++;dl.tv_nsec-=1000000000L;}
    int e=pthread_cond_timedwait(cond,&s->lock,&dl);
    if(e!=ETIMEDOUT)return e;
    struct DGMemoryRing *request=&s->ring[0];
    int idle_server=writing?s->server_blocked_writing:(s->server_blocked_reading&&!request->used&&!request->borrowed_remaining);
    struct timespec now;clock_gettime(CLOCK_MONOTONIC,&now);
    /* track how long the deadlock has persisted */
    static __thread struct timespec since;static __thread struct DGMemoryStream *since_stream;
    if(since_stream!=s||!idle_server){since_stream=idle_server?s:NULL;since=now;}
    if(idle_server&&(now.tv_sec-since.tv_sec)*1000L+(now.tv_nsec-since.tv_nsec)/1000000L>=ms){since_stream=NULL;return ETIMEDOUT;}
    if(!idle_server&&!s->slow_logged){s->slow_logged=1;fprintf(stderr,"snowbridge-gl: a guest request has been executing for more than 1 s (long command); not cancelling\n");}
    return 0;                                                       /* spurious wake-up: the caller re-checks its condition */
}
#define DG_WAIT(cond,writing_) DGMemoryWaitX(s,(cond),server,(writing_))
#endif
static ssize_t DGMemoryVectorIO(struct DGMemoryStream *s,int server,int writing,const struct iovec *v,int count)
{
    if(!s || count<0 || count>1024 || (count && !v)){errno=EINVAL;return -1;}
    size_t total=0;
    for(int i=0;i<count;++i){
        if(v[i].iov_len>(size_t)SSIZE_MAX-total || (v[i].iov_len && !v[i].iov_base)){errno=EINVAL;return -1;}
        total+=v[i].iov_len;
    }
    if(!total)return 0;
    unsigned direction=writing?(server?1:0):(server?0:1);
#ifndef __linux__
#define DG_WAIT(cond,writing_) pthread_cond_wait((cond),&s->lock)
#endif
    pthread_mutex_lock(&s->lock);struct DGMemoryRing *r=&s->ring[direction];
    while(!s->closed && !s->cancelled && (writing?(r->borrowed || r->used==DG_MEMORY_RING_BYTES):
                                 (!r->used && !r->borrowed_remaining))){
        int error=DG_WAIT(writing?&s->writable[direction]:&s->readable[direction],writing);
        if(error){if(error==ETIMEDOUT){s->cancelled=1;DGMemoryWake(s);}pthread_mutex_unlock(&s->lock);errno=error;return -1;}
    }
    if((writing && s->closed) || s->cancelled || (!writing && !r->used && !r->borrowed_remaining)){
        pthread_mutex_unlock(&s->lock);if(writing){errno=EPIPE;return -1;}return 0;
    }
    if(writing && total>DG_MEMORY_RING_BYTES){
        /* Preserve the ring for small asynchronous commands/headers. Large
         * pixel uploads and replies already require a reader; avoid bouncing
         * every 64 KB through the ring. A queued header stays ahead of this
         * borrowed body: readers must drain ring bytes before these vectors.
         * The caller retains the source until this blocking write returns. */
        r->borrowed=v;r->borrowed_index=0;r->borrowed_offset=0;r->borrowed_remaining=total;
        pthread_cond_signal(&s->readable[direction]);int error=0;
        while(r->borrowed_remaining && !s->closed && !error)
            error=DG_WAIT(&s->writable[direction],1);
        if(error==ETIMEDOUT){s->cancelled=1;DGMemoryWake(s);}
        size_t done=total-r->borrowed_remaining;
        r->borrowed=NULL;r->borrowed_remaining=0;
        pthread_cond_broadcast(&s->writable[direction]);
        pthread_mutex_unlock(&s->lock);
        if(done)return (ssize_t)done;
        errno=error?error:EPIPE;return -1;
    }
    if(!writing && !r->used && r->borrowed_remaining){
        size_t wanted=total<r->borrowed_remaining?total:r->borrowed_remaining,done=0;
        for(int i=0;i<count && done<wanted;++i){
            unsigned char *destination=v[i].iov_base;size_t left=v[i].iov_len;
            if(left>wanted-done)left=wanted-done;
            while(left){
                const struct iovec *source=&r->borrowed[r->borrowed_index];
                size_t n=source->iov_len-r->borrowed_offset;
                if(!n){++r->borrowed_index;r->borrowed_offset=0;continue;}
                if(n>left)n=left;
                memcpy(destination,(const unsigned char *)source->iov_base+r->borrowed_offset,n);
                destination+=n;left-=n;done+=n;r->borrowed_offset+=n;r->borrowed_remaining-=n;
            }
        }
        /* Wake the borrowing owner only once its entire borrowed transfer has
         * been consumed, avoiding spurious lock contention on partial chunks. */
        if(!r->borrowed_remaining)pthread_cond_broadcast(&s->writable[direction]);
        pthread_mutex_unlock(&s->lock);return (ssize_t)done;
    }
    size_t available=writing?DG_MEMORY_RING_BYTES-r->used:r->used;
    size_t wanted=total<available?total:available,done=0;
    for(int i=0;i<count && done<wanted;++i){
        unsigned char *bytes=v[i].iov_base;size_t left=v[i].iov_len;
        if(left>wanted-done)left=wanted-done;
        while(left){
            size_t at=writing?(r->first+r->used)%DG_MEMORY_RING_BYTES:r->first;
            size_t n=DG_MEMORY_RING_BYTES-at;if(n>left)n=left;
            if(writing){memcpy(r->bytes+at,bytes,n);r->used+=n;}
            else {memcpy(bytes,r->bytes+at,n);r->first=(at+n)%DG_MEMORY_RING_BYTES;r->used-=n;}
            bytes+=n;left-=n;done+=n;
        }
    }
    pthread_cond_signal(writing?&s->readable[direction]:&s->writable[direction]);
    pthread_mutex_unlock(&s->lock);return (ssize_t)done;
}
ssize_t DGMemoryClientReadv(struct DGMemoryStream *s,const struct iovec *v,int n)
{return DGMemoryVectorIO(s,0,0,v,n);}
ssize_t DGMemoryClientWritev(struct DGMemoryStream *s,const struct iovec *v,int n)
{return DGMemoryVectorIO(s,0,1,v,n);}
ssize_t DGMemoryClientRead(struct DGMemoryStream *s,void *p,size_t n)
{struct iovec v={p,n};return DGMemoryVectorIO(s,0,0,&v,1);}
ssize_t DGMemoryClientWrite(struct DGMemoryStream *s,const void *p,size_t n)
{struct iovec v={(void *)p,n};return DGMemoryVectorIO(s,0,1,&v,1);}
ssize_t DGMemoryServerRead(struct DGMemoryStream *s,void *p,size_t n)
{struct iovec v={p,n};return DGMemoryVectorIO(s,1,0,&v,1);}
ssize_t DGMemoryServerWrite(struct DGMemoryStream *s,const void *p,size_t n)
{struct iovec v={(void *)p,n};return DGMemoryVectorIO(s,1,1,&v,1);}
ssize_t DGMemoryServerWritev(struct DGMemoryStream *s,const struct iovec *v,int n)
{return DGMemoryVectorIO(s,1,1,v,n);}
int DGMemoryStreamShutdown(struct DGMemoryStream *s)
{
    if(!s){errno=EINVAL;return -1;}
    pthread_mutex_lock(&s->lock);s->closed=s->cancelled=1;DGMemoryWake(s);
    pthread_mutex_unlock(&s->lock);return 0;
}
static int DGMemoryClose(struct DGMemoryStream *s,int wait)
{
    if(!s){errno=EINVAL;return -1;}
    pthread_mutex_lock(&s->lock);
    if(s->client_closed){pthread_mutex_unlock(&s->lock);errno=EBADF;return -1;}
    // Graceful EOF: the interpreter must still see already accepted void
    // commands (e.g. a final publication before producer destruction).
    // A reset uses Shutdown first and deliberately aborts that old generation.
    s->client_closed=s->closed=1;DGMemoryWake(s);
    // Keep the client's reference while asleep. Shutdown/EOF can wake a
    // reader before the worker has retired its GPU resources; only callback
    // return qualifies this wait. Closed output unblocks an unread reply.
    while(wait && !s->worker_finished)pthread_cond_wait(&s->readable[0],&s->lock);
    unsigned destroy=!--s->refs;pthread_mutex_unlock(&s->lock);
    if(destroy)DGMemoryDestroy(s);return 0;
}
int DGMemoryStreamClose(struct DGMemoryStream *s)
{return DGMemoryClose(s,0);}
int DGMemoryStreamCloseAndWait(struct DGMemoryStream *s)
{return DGMemoryClose(s,1);}

#ifdef __linux__
/* SBStreamWait support: 1 when the next client call would not block (see passthrough-opengl-host.c SBStreamWait). */
int DGMemoryStreamWait(struct DGMemoryStream *s,int for_write,size_t bytes,uint64_t timeout_ns)
{
    if(!s)return 1;
    struct timespec dl;int timed=timeout_ns>0,have_deadline=0;   /* the deadline (a clock read) is only computed if we really have to wait */
    pthread_mutex_lock(&s->lock);int ready;
    for(;;){
        if(s->closed||s->cancelled){ready=1;break;}
        if(!for_write){struct DGMemoryRing *r=&s->ring[1];ready=r->used||r->borrowed_remaining;}
        else{struct DGMemoryRing *r=&s->ring[0];
            if(r->borrowed)ready=0;
            else if(bytes<=DG_MEMORY_RING_BYTES-r->used&&bytes<=DG_MEMORY_RING_BYTES)ready=1;       /* fits in the ring */
            else ready=s->server_blocked_reading&&!r->used;}                                           /* large write: executor idle and can consume it */
        if(ready||!timed)break;
        if(!have_deadline){clock_gettime(CLOCK_REALTIME,&dl);dl.tv_sec+=timeout_ns/1000000000ull;dl.tv_nsec+=(long)(timeout_ns%1000000000ull);
            if(dl.tv_nsec>=1000000000L){dl.tv_sec++;dl.tv_nsec-=1000000000L;}have_deadline=1;}
        int e=pthread_cond_timedwait(for_write?&s->writable[0]:&s->readable[1],&s->lock,&dl);
        if(e==ETIMEDOUT){ready=0;break;}
        if(e){ready=1;break;}
    }
    pthread_mutex_unlock(&s->lock);return ready;
}
#endif
