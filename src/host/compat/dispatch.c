/* SnowBridge compat: serial queues for the executor's deferred cleanup (one worker thread per queue,
 * created on first use; work runs in order; sync waits for completion). */
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct job { struct job *next; dispatch_function_t fn; void *ctx; int *done; pthread_cond_t *cv; };
struct dispatch_queue_s {
    pthread_mutex_t lock; pthread_cond_t wake, finished;
    struct job *first, *last; int running, refs, stop;
    pthread_t thread;
};
dispatch_queue_attr_t dispatch_queue_attr_make_with_qos_class(dispatch_queue_attr_t a, int q, int r)
{ (void)q; (void)r; return a; }
static void *worker(void *opaque)
{
    struct dispatch_queue_s *q = opaque;
    pthread_mutex_lock(&q->lock);
    for (;;) {
        while (!q->first && !q->stop) pthread_cond_wait(&q->wake, &q->lock);
        if (!q->first) break;
        struct job *j = q->first; q->first = j->next; if (!q->first) q->last = NULL;
        pthread_mutex_unlock(&q->lock);
        j->fn(j->ctx);
        pthread_mutex_lock(&q->lock);
        if (j->done) { *j->done = 1; pthread_cond_broadcast(&q->finished); }
        else free(j);
    }
    pthread_mutex_unlock(&q->lock);
    pthread_mutex_destroy(&q->lock); pthread_cond_destroy(&q->wake); pthread_cond_destroy(&q->finished);
    free(q);
    return NULL;
}
dispatch_queue_t dispatch_queue_create(const char *label, dispatch_queue_attr_t attr)
{
    (void)label; (void)attr;
    struct dispatch_queue_s *q = calloc(1, sizeof(*q));
    if (!q) return NULL;
    pthread_mutex_init(&q->lock, NULL); pthread_cond_init(&q->wake, NULL); pthread_cond_init(&q->finished, NULL);
    q->refs = 1;
    if (pthread_create(&q->thread, NULL, worker, q)) { free(q); return NULL; }
    pthread_detach(q->thread);
    return q;
}
static int enqueue(struct dispatch_queue_s *q, struct job *j)
{
    pthread_mutex_lock(&q->lock);
    if (q->stop) { pthread_mutex_unlock(&q->lock); return -1; }
    if (q->last) q->last->next = j; else q->first = j;
    q->last = j; pthread_cond_signal(&q->wake);
    pthread_mutex_unlock(&q->lock);
    return 0;
}
void dispatch_async_f(dispatch_queue_t q, void *ctx, dispatch_function_t fn)
{
    struct job *j = calloc(1, sizeof(*j));
    if (!j) { fn(ctx); return; }
    j->fn = fn; j->ctx = ctx;
    if (enqueue(q, j)) { free(j); fn(ctx); }
}
void dispatch_sync_f(dispatch_queue_t q, void *ctx, dispatch_function_t fn)
{
    int done = 0; struct job j = { NULL, fn, ctx, &done, NULL };
    if (enqueue(q, &j)) { fn(ctx); return; }
    pthread_mutex_lock(&q->lock);
    while (!done) pthread_cond_wait(&q->finished, &q->lock);
    pthread_mutex_unlock(&q->lock);
}
void dispatch_release(dispatch_queue_t q)
{
    if (!q) return;
    pthread_mutex_lock(&q->lock);
    if (--q->refs == 0) { q->stop = 1; pthread_cond_signal(&q->wake); }   /* worker drains, then frees */
    pthread_mutex_unlock(&q->lock);
}
