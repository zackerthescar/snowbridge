/* SnowBridge compat: tiny CoreFoundation subset (refcounted objects, strings, numbers,
 * booleans, data, arrays, dictionaries) sufficient for the VIM executor.  See cf.c. */
#ifndef SNOWBRIDGE_COREFOUNDATION_H
#define SNOWBRIDGE_COREFOUNDATION_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef unsigned char Boolean;
typedef unsigned char UInt8;
typedef signed int SInt32;
typedef unsigned int UInt32;
typedef SInt32 OSStatus;
typedef long CFIndex;
typedef unsigned long CFTypeID;
typedef unsigned long CFHashCode;
typedef const void *CFTypeRef;
typedef const struct __CFString *CFStringRef;
typedef const struct __CFNumber *CFNumberRef;
typedef const struct __CFBoolean *CFBooleanRef;
typedef const struct __CFData *CFDataRef;
typedef const struct __CFArray *CFArrayRef;
typedef struct __CFArray *CFMutableArrayRef;
typedef const struct __CFDictionary *CFDictionaryRef;
typedef struct __CFDictionary *CFMutableDictionaryRef;
typedef const struct __CFAllocator *CFAllocatorRef;
typedef const struct __CFBundle *CFBundleRef;
typedef const void *CFPropertyListRef;
typedef struct { CFIndex location, length; } CFRange;
typedef uint32_t CFStringEncoding;
typedef int CFComparisonResult;
typedef uint32_t CFOptionFlags;
typedef uint32_t CFStringCompareFlags;
#define kCFNotFound ((CFIndex)-1)
#define kCFAllocatorDefault ((CFAllocatorRef)0)
#define kCFAllocatorNull ((CFAllocatorRef)0)
#define kCFStringEncodingASCII 0x0600
#define kCFStringEncodingUTF8 0x08000100
#define kCFPropertyListImmutable 0
typedef enum { kCFNumberSInt8Type=1, kCFNumberSInt16Type=2, kCFNumberSInt32Type=3, kCFNumberSInt64Type=4,
    kCFNumberFloat32Type=5, kCFNumberFloat64Type=6, kCFNumberCharType=7, kCFNumberShortType=8,
    kCFNumberIntType=9, kCFNumberLongType=10, kCFNumberLongLongType=11, kCFNumberFloatType=12,
    kCFNumberDoubleType=13, kCFNumberCFIndexType=14 } CFNumberType;
typedef struct { CFIndex version; const void *(*retain)(CFAllocatorRef, const void *);
    void (*release)(CFAllocatorRef, const void *); CFStringRef (*copyDescription)(const void *);
    Boolean (*equal)(const void *, const void *); } CFArrayCallBacks;
typedef CFArrayCallBacks CFDictionaryValueCallBacks;
typedef struct { CFIndex version; const void *(*retain)(CFAllocatorRef, const void *);
    void (*release)(CFAllocatorRef, const void *); CFStringRef (*copyDescription)(const void *);
    Boolean (*equal)(const void *, const void *); CFHashCode (*hash)(const void *); } CFDictionaryKeyCallBacks;
extern const CFArrayCallBacks kCFTypeArrayCallBacks;
extern const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks;
extern const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks;
extern const CFBooleanRef kCFBooleanTrue, kCFBooleanFalse;

CFTypeRef CFRetain(CFTypeRef cf);
void CFRelease(CFTypeRef cf);
CFIndex CFGetRetainCount(CFTypeRef cf);
CFTypeID CFGetTypeID(CFTypeRef cf);
Boolean CFEqual(CFTypeRef a, CFTypeRef b);
CFHashCode CFHash(CFTypeRef cf);

CFTypeID CFStringGetTypeID(void);
CFTypeID CFNumberGetTypeID(void);
CFTypeID CFBooleanGetTypeID(void);
CFTypeID CFDataGetTypeID(void);
CFTypeID CFArrayGetTypeID(void);
CFTypeID CFDictionaryGetTypeID(void);

CFStringRef __CFStringMakeConstantString(const char *cstr);
#define CFSTR(s) __CFStringMakeConstantString("" s)
CFStringRef CFStringCreateWithCString(CFAllocatorRef a, const char *c, CFStringEncoding enc);
CFStringRef CFStringCreateCopy(CFAllocatorRef a, CFStringRef s);
Boolean CFStringGetCString(CFStringRef s, char *buffer, CFIndex size, CFStringEncoding enc);
const char *CFStringGetCStringPtr(CFStringRef s, CFStringEncoding enc);
CFIndex CFStringGetLength(CFStringRef s);
Boolean CFStringHasPrefix(CFStringRef s, CFStringRef prefix);
CFRange CFStringFind(CFStringRef s, CFStringRef needle, CFStringCompareFlags flags);

CFNumberRef CFNumberCreate(CFAllocatorRef a, CFNumberType t, const void *value);
Boolean CFNumberGetValue(CFNumberRef n, CFNumberType t, void *value);
Boolean CFBooleanGetValue(CFBooleanRef b);

CFDataRef CFDataCreate(CFAllocatorRef a, const UInt8 *bytes, CFIndex length);
const UInt8 *CFDataGetBytePtr(CFDataRef d);
CFIndex CFDataGetLength(CFDataRef d);

CFArrayRef CFArrayCreate(CFAllocatorRef a, const void **values, CFIndex count, const CFArrayCallBacks *cb);
CFMutableArrayRef CFArrayCreateMutable(CFAllocatorRef a, CFIndex capacity, const CFArrayCallBacks *cb);
void CFArrayAppendValue(CFMutableArrayRef a, const void *value);
CFIndex CFArrayGetCount(CFArrayRef a);
const void *CFArrayGetValueAtIndex(CFArrayRef a, CFIndex i);

CFMutableDictionaryRef CFDictionaryCreateMutable(CFAllocatorRef a, CFIndex capacity,
    const CFDictionaryKeyCallBacks *kcb, const CFDictionaryValueCallBacks *vcb);
CFMutableDictionaryRef CFDictionaryCreateMutableCopy(CFAllocatorRef a, CFIndex capacity, CFDictionaryRef d);
void CFDictionarySetValue(CFMutableDictionaryRef d, const void *key, const void *value);
const void *CFDictionaryGetValue(CFDictionaryRef d, const void *key);
void CFDictionaryRemoveValue(CFMutableDictionaryRef d, const void *key);
CFIndex CFDictionaryGetCount(CFDictionaryRef d);

/* No property-list parser: callers get NULL, which every executor use treats as "not configured". */
CFPropertyListRef CFPropertyListCreateWithData(CFAllocatorRef a, CFDataRef data, CFOptionFlags opts,
    void *format, void *error);

CFBundleRef CFBundleGetMainBundle(void);
CFStringRef CFBundleGetIdentifier(CFBundleRef b);
CFTypeRef CFBundleGetValueForInfoDictionaryKey(CFBundleRef b, CFStringRef key);

#define CFSwapInt32LittleToHost(x) ((uint32_t)(x))
#ifdef __cplusplus
}
#endif
#endif
