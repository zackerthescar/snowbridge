/* SnowBridge compat: serial dispatch queues (the only libdispatch feature the executor uses). */
#ifndef SB_DISPATCH_H
#define SB_DISPATCH_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct dispatch_queue_s *dispatch_queue_t;
typedef const struct dispatch_queue_attr_s *dispatch_queue_attr_t;
typedef void (*dispatch_function_t)(void *);
#define DISPATCH_QUEUE_SERIAL ((dispatch_queue_attr_t)0)
#define QOS_CLASS_USER_INTERACTIVE 0x21
#define QOS_CLASS_USER_INITIATED 0x19
#define QOS_CLASS_UTILITY 0x11
#define QOS_CLASS_BACKGROUND 0x09
dispatch_queue_attr_t dispatch_queue_attr_make_with_qos_class(dispatch_queue_attr_t attr, int qos, int relative);
dispatch_queue_t dispatch_queue_create(const char *label, dispatch_queue_attr_t attr);
void dispatch_async_f(dispatch_queue_t q, void *context, dispatch_function_t work);
void dispatch_sync_f(dispatch_queue_t q, void *context, dispatch_function_t work);
void dispatch_release(dispatch_queue_t q);
static inline int pthread_set_qos_class_self_np(int qos, int rel) { (void)qos; (void)rel; return 0; }
#ifdef __cplusplus
}
#endif
#endif
