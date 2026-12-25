/* SnowBridge compat: CoreFoundation subset.  Objects are heap blocks starting with a
 * type/refcount header; constants (CFSTR, booleans) are immortal. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdlib.h>
#include <stdio.h>
#include <pthread.h>

enum { T_STRING = 1, T_NUMBER, T_BOOLEAN, T_DATA, T_ARRAY, T_DICT, T_OBJECT_BASE = 64 };
struct cfhead { unsigned type; long refs; /* refs < 0: immortal */ };
struct __CFString { struct cfhead h; CFIndex len; char *s; };
struct __CFNumber { struct cfhead h; int isfloat; int64_t i; double d; };
struct __CFBoolean { struct cfhead h; int v; };
struct __CFData { struct cfhead h; CFIndex len; UInt8 *p; };
struct __CFArray { struct cfhead h; CFIndex n, cap; const void **v; CFArrayCallBacks cb; };
struct __CFDictionary { struct cfhead h; CFIndex n, cap; const void **k, **v;
    CFDictionaryKeyCallBacks kcb; CFDictionaryValueCallBacks vcb; };
struct __CFBundle { int unused; };
struct cfobject { struct cfhead h; void (*destroy)(void *); };

static const void *tr(CFAllocatorRef a, const void *p) { (void)a; return CFRetain(p); }
static void trl(CFAllocatorRef a, const void *p) { (void)a; CFRelease(p); }
static Boolean teq(const void *a, const void *b) { return CFEqual(a, b); }
static CFHashCode thash(const void *a) { return CFHash(a); }
const CFArrayCallBacks kCFTypeArrayCallBacks = { 0, tr, trl, NULL, teq };
const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks = { 0, tr, trl, NULL, teq, thash };
const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks = { 0, tr, trl, NULL, teq };
static struct __CFBoolean cf_true = { { T_BOOLEAN, -1 }, 1 }, cf_false = { { T_BOOLEAN, -1 }, 0 };
const CFBooleanRef kCFBooleanTrue = &cf_true, kCFBooleanFalse = &cf_false;

static void *cf_alloc(unsigned type, size_t size)
{ struct cfhead *h = calloc(1, size); if (h) { h->type = type; h->refs = 1; } return h; }

CFTypeRef CFRetain(CFTypeRef cf)
{ struct cfhead *h = (struct cfhead *)cf; if (h && h->refs > 0) __atomic_add_fetch(&h->refs, 1, __ATOMIC_RELAXED); return cf; }
CFIndex CFGetRetainCount(CFTypeRef cf) { const struct cfhead *h = cf; return h ? (h->refs < 0 ? 1 << 30 : h->refs) : 0; }
void CFRelease(CFTypeRef cf)
{
    struct cfhead *h = (struct cfhead *)cf;
    if (!h || h->refs < 0) return;
    if (__atomic_sub_fetch(&h->refs, 1, __ATOMIC_ACQ_REL) != 0) return;
    switch (h->type) {
    case T_STRING: free(((struct __CFString *)h)->s); break;
    case T_DATA: free(((struct __CFData *)h)->p); break;
    case T_ARRAY: { struct __CFArray *a = (void *)h;
        for (CFIndex i = 0; i < a->n; ++i) if (a->cb.release) a->cb.release(NULL, a->v[i]);
        free(a->v); break; }
    case T_DICT: { struct __CFDictionary *d = (void *)h;
        for (CFIndex i = 0; i < d->n; ++i) { if (d->kcb.release) d->kcb.release(NULL, d->k[i]);
            if (d->vcb.release) d->vcb.release(NULL, d->v[i]); }
        free(d->k); free(d->v); break; }
    }
    if (h->type >= T_OBJECT_BASE) { struct cfobject *o = (void *)h; if (o->destroy) o->destroy(o); }
    free(h);
}
CFTypeID CFGetTypeID(CFTypeRef cf) { return cf ? ((const struct cfhead *)cf)->type : 0; }
CFTypeID CFStringGetTypeID(void) { return T_STRING; }
CFTypeID CFNumberGetTypeID(void) { return T_NUMBER; }
CFTypeID CFBooleanGetTypeID(void) { return T_BOOLEAN; }
CFTypeID CFDataGetTypeID(void) { return T_DATA; }
CFTypeID CFArrayGetTypeID(void) { return T_ARRAY; }
CFTypeID CFDictionaryGetTypeID(void) { return T_DICT; }

Boolean CFEqual(CFTypeRef a, CFTypeRef b)
{
    if (a == b) return 1;
    if (!a || !b) return 0;
    const struct cfhead *x = a, *y = b;
    if (x->type != y->type) return 0;
    switch (x->type) {
    case T_STRING: return !strcmp(((const struct __CFString *)a)->s, ((const struct __CFString *)b)->s);
    case T_NUMBER: { const struct __CFNumber *p = a, *q = b;
        return p->isfloat == q->isfloat && (p->isfloat ? p->d == q->d : p->i == q->i); }
    case T_BOOLEAN: return ((const struct __CFBoolean *)a)->v == ((const struct __CFBoolean *)b)->v;
    case T_DATA: { const struct __CFData *p = a, *q = b; return p->len == q->len && !memcmp(p->p, q->p, (size_t)p->len); }
    default: return 0;
    }
}
CFHashCode CFHash(CFTypeRef cf)
{
    if (!cf) return 0;
    const struct cfhead *h = cf; CFHashCode x = 1469598103934665603ul;
    const unsigned char *p = NULL; size_t n = 0;
    if (h->type == T_STRING) { p = (const void *)((const struct __CFString *)cf)->s; n = strlen((const char *)p); }
    else if (h->type == T_NUMBER) { p = (const void *)&((const struct __CFNumber *)cf)->i; n = 8; }
    else return (CFHashCode)(uintptr_t)cf;
    while (n--) x = (x ^ *p++) * 1099511628211ul;
    return x;
}

/* ---- strings ---- */
static pthread_mutex_t const_lock = PTHREAD_MUTEX_INITIALIZER;
static struct __CFString **const_strings; static size_t const_count, const_cap;
CFStringRef __CFStringMakeConstantString(const char *c)
{
    pthread_mutex_lock(&const_lock);
    for (size_t i = 0; i < const_count; ++i)
        if (!strcmp(const_strings[i]->s, c)) { CFStringRef r = const_strings[i]; pthread_mutex_unlock(&const_lock); return r; }
    struct __CFString *s = cf_alloc(T_STRING, sizeof(*s));
    if (s) { s->h.refs = -1; s->s = strdup(c); s->len = (CFIndex)strlen(c);
        if (const_count == const_cap) { const_cap = const_cap ? const_cap * 2 : 64;
            const_strings = realloc(const_strings, const_cap * sizeof(*const_strings)); }
        const_strings[const_count++] = s; }
    pthread_mutex_unlock(&const_lock);
    return s;
}
CFStringRef CFStringCreateWithCString(CFAllocatorRef a, const char *c, CFStringEncoding enc)
{ (void)a; (void)enc; if (!c) return NULL; struct __CFString *s = cf_alloc(T_STRING, sizeof(*s));
  if (s) { s->s = strdup(c); s->len = (CFIndex)strlen(c); } return s; }
CFStringRef CFStringCreateCopy(CFAllocatorRef a, CFStringRef s)
{ if (!s) return NULL; if (s->h.refs < 0) return s; return CFStringCreateWithCString(a, s->s, 0); }
Boolean CFStringGetCString(CFStringRef s, char *buf, CFIndex size, CFStringEncoding enc)
{ (void)enc; if (!s || !buf || size <= 0 || (CFIndex)strlen(s->s) >= size) return 0; strcpy(buf, s->s); return 1; }
const char *CFStringGetCStringPtr(CFStringRef s, CFStringEncoding enc) { (void)enc; return s ? s->s : NULL; }
CFIndex CFStringGetLength(CFStringRef s) { return s ? s->len : 0; }
Boolean CFStringHasPrefix(CFStringRef s, CFStringRef p)
{ return s && p && !strncmp(s->s, p->s, strlen(p->s)); }
CFRange CFStringFind(CFStringRef s, CFStringRef n, CFStringCompareFlags f)
{ (void)f; CFRange r = { kCFNotFound, 0 }; if (!s || !n) return r;
  const char *at = strstr(s->s, n->s); if (at) { r.location = at - s->s; r.length = (CFIndex)strlen(n->s); } return r; }

/* ---- numbers ---- */
CFNumberRef CFNumberCreate(CFAllocatorRef a, CFNumberType t, const void *v)
{
    (void)a; struct __CFNumber *n = cf_alloc(T_NUMBER, sizeof(*n)); if (!n || !v) { free(n); return NULL; }
    switch (t) {
    case kCFNumberSInt8Type: case kCFNumberCharType: n->i = *(const int8_t *)v; break;
    case kCFNumberSInt16Type: case kCFNumberShortType: n->i = *(const int16_t *)v; break;
    case kCFNumberSInt32Type: case kCFNumberIntType: n->i = *(const int32_t *)v; break;
    case kCFNumberSInt64Type: case kCFNumberLongType: case kCFNumberLongLongType: case kCFNumberCFIndexType:
        n->i = *(const int64_t *)v; break;
    case kCFNumberFloat32Type: case kCFNumberFloatType: n->isfloat = 1; n->d = *(const float *)v; break;
    default: n->isfloat = 1; n->d = *(const double *)v; break;
    }
    if (!n->isfloat) n->d = (double)n->i; else n->i = (int64_t)n->d;
    return n;
}
Boolean CFNumberGetValue(CFNumberRef n, CFNumberType t, void *out)
{
    if (!n || !out) return 0;
    switch (t) {
    case kCFNumberSInt8Type: case kCFNumberCharType: *(int8_t *)out = (int8_t)n->i; break;
    case kCFNumberSInt16Type: case kCFNumberShortType: *(int16_t *)out = (int16_t)n->i; break;
    case kCFNumberSInt32Type: case kCFNumberIntType: *(int32_t *)out = (int32_t)n->i; break;
    case kCFNumberSInt64Type: case kCFNumberLongType: case kCFNumberLongLongType: case kCFNumberCFIndexType:
        *(int64_t *)out = n->i; break;
    case kCFNumberFloat32Type: case kCFNumberFloatType: *(float *)out = (float)n->d; break;
    default: *(double *)out = n->d; break;
    }
    return 1;
}
Boolean CFBooleanGetValue(CFBooleanRef b) { return b && b->v; }

/* ---- data ---- */
CFDataRef CFDataCreate(CFAllocatorRef a, const UInt8 *bytes, CFIndex len)
{
    (void)a; if (len < 0 || (len && !bytes)) return NULL;
    struct __CFData *d = cf_alloc(T_DATA, sizeof(*d));
    if (!d) return NULL; d->p = malloc(len ? (size_t)len : 1);
    if (!d->p) { free(d); return NULL; }
    if (len) memcpy(d->p, bytes, (size_t)len); d->len = len; return d;
}
const UInt8 *CFDataGetBytePtr(CFDataRef d) { return d ? d->p : NULL; }
CFIndex CFDataGetLength(CFDataRef d) { return d ? d->len : 0; }

/* ---- arrays ---- */
static void array_push(struct __CFArray *a, const void *v)
{
    if (a->n == a->cap) { a->cap = a->cap ? a->cap * 2 : 8; a->v = realloc(a->v, (size_t)a->cap * sizeof(*a->v)); }
    a->v[a->n++] = a->cb.retain ? a->cb.retain(NULL, v) : v;
}
CFMutableArrayRef CFArrayCreateMutable(CFAllocatorRef al, CFIndex cap, const CFArrayCallBacks *cb)
{ (void)al; (void)cap; struct __CFArray *a = cf_alloc(T_ARRAY, sizeof(*a)); if (a && cb) a->cb = *cb; return a; }
CFArrayRef CFArrayCreate(CFAllocatorRef al, const void **values, CFIndex n, const CFArrayCallBacks *cb)
{ struct __CFArray *a = CFArrayCreateMutable(al, n, cb); for (CFIndex i = 0; a && i < n; ++i) array_push(a, values[i]); return a; }
void CFArrayAppendValue(CFMutableArrayRef a, const void *v) { if (a) array_push(a, v); }
CFIndex CFArrayGetCount(CFArrayRef a) { return a ? a->n : 0; }
const void *CFArrayGetValueAtIndex(CFArrayRef a, CFIndex i) { return a && i >= 0 && i < a->n ? a->v[i] : NULL; }

/* ---- dictionaries (linear; the executor's dictionaries have a handful of keys) ---- */
static CFIndex dict_find(CFDictionaryRef d, const void *key)
{
    for (CFIndex i = 0; i < d->n; ++i)
        if (d->k[i] == key || (d->kcb.equal && d->kcb.equal(d->k[i], key))) return i;
    return -1;
}
CFMutableDictionaryRef CFDictionaryCreateMutable(CFAllocatorRef al, CFIndex cap,
    const CFDictionaryKeyCallBacks *kcb, const CFDictionaryValueCallBacks *vcb)
{ (void)al; (void)cap; struct __CFDictionary *d = cf_alloc(T_DICT, sizeof(*d));
  if (d) { if (kcb) d->kcb = *kcb; if (vcb) d->vcb = *vcb; } return d; }
void CFDictionarySetValue(CFMutableDictionaryRef d, const void *k, const void *v)
{
    if (!d) return;
    CFIndex i = dict_find(d, k);
    if (i >= 0) { const void *old = d->v[i]; d->v[i] = d->vcb.retain ? d->vcb.retain(NULL, v) : v;
        if (d->vcb.release) d->vcb.release(NULL, old); return; }
    if (d->n == d->cap) { d->cap = d->cap ? d->cap * 2 : 8;
        d->k = realloc(d->k, (size_t)d->cap * sizeof(*d->k)); d->v = realloc(d->v, (size_t)d->cap * sizeof(*d->v)); }
    d->k[d->n] = d->kcb.retain ? d->kcb.retain(NULL, k) : k;
    d->v[d->n] = d->vcb.retain ? d->vcb.retain(NULL, v) : v; ++d->n;
}
CFMutableDictionaryRef CFDictionaryCreateMutableCopy(CFAllocatorRef al, CFIndex cap, CFDictionaryRef s)
{
    struct __CFDictionary *d = CFDictionaryCreateMutable(al, cap, s ? &s->kcb : NULL, s ? &s->vcb : NULL);
    for (CFIndex i = 0; d && s && i < s->n; ++i) CFDictionarySetValue(d, s->k[i], s->v[i]);
    return d;
}
const void *CFDictionaryGetValue(CFDictionaryRef d, const void *k)
{ if (!d) return NULL; CFIndex i = dict_find(d, k); return i < 0 ? NULL : d->v[i]; }
void CFDictionaryRemoveValue(CFMutableDictionaryRef d, const void *k)
{
    if (!d) return; CFIndex i = dict_find(d, k); if (i < 0) return;
    if (d->kcb.release) d->kcb.release(NULL, d->k[i]);
    if (d->vcb.release) d->vcb.release(NULL, d->v[i]);
    memmove(d->k + i, d->k + i + 1, (size_t)(d->n - i - 1) * sizeof(*d->k));
    memmove(d->v + i, d->v + i + 1, (size_t)(d->n - i - 1) * sizeof(*d->v)); --d->n;
}
CFIndex CFDictionaryGetCount(CFDictionaryRef d) { return d ? d->n : 0; }

CFPropertyListRef CFPropertyListCreateWithData(CFAllocatorRef a, CFDataRef d, CFOptionFlags o, void *f, void *e)
{ (void)a; (void)d; (void)o; (void)f; (void)e; return NULL; }
CFBundleRef CFBundleGetMainBundle(void) { return NULL; }
CFStringRef CFBundleGetIdentifier(CFBundleRef b) { (void)b; return NULL; }
CFTypeRef CFBundleGetValueForInfoDictionaryKey(CFBundleRef b, CFStringRef k) { (void)b; (void)k; return NULL; }

/* Extension objects (IOSurface): `size` bytes, the first sizeof(struct SBCFObject) reserved.
 * `type` >= 64 so CFGetTypeID separates them from the built-in classes. */
void *SBCFObjectCreate(unsigned type, size_t size, void (*destroy)(void *))
{
    if (type < T_OBJECT_BASE || size < sizeof(struct cfobject)) return NULL;
    struct cfobject *o = cf_alloc(type, size);
    if (o) o->destroy = destroy;
    return o;
}
