/* SnowBridge compat: IOSurface as a refcounted, process-local, CPU-memory object with
 * explicit Lock/Unlock coherence against GL textures bound with CGLTexImageIOSurface2D.
 * Single-plane surfaces only. See src/host/compat/iosurface.c. */
#ifndef SNOWBRIDGE_IOSURFACE_H
#define SNOWBRIDGE_IOSURFACE_H
#include <CoreFoundation/CoreFoundation.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef int kern_return_t;
typedef kern_return_t IOReturn;
typedef uint32_t IOSurfaceID;
typedef uint32_t IOOptionBits;
typedef struct __IOSurface *IOSurfaceRef;
#define KERN_SUCCESS 0
#define KERN_FAILURE 5
#define KERN_INVALID_ARGUMENT 4
#define kIOReturnSuccess 0
#define kIOReturnError ((IOReturn)0xe00002bc)
#define kIOReturnBadArgument ((IOReturn)0xe00002c2)
enum { kIOSurfaceLockReadOnly = 1, kIOSurfaceLockAvoidSync = 2 };
extern const CFStringRef kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfaceBytesPerRow,
    kIOSurfacePixelFormat, kIOSurfaceAllocSize, kIOSurfaceElementWidth, kIOSurfaceElementHeight;

IOSurfaceRef IOSurfaceCreate(CFDictionaryRef properties);
IOSurfaceID IOSurfaceGetID(IOSurfaceRef s);
size_t IOSurfaceGetWidth(IOSurfaceRef s);
size_t IOSurfaceGetHeight(IOSurfaceRef s);
size_t IOSurfaceGetBytesPerRow(IOSurfaceRef s);
size_t IOSurfaceGetBytesPerElement(IOSurfaceRef s);
size_t IOSurfaceGetElementWidth(IOSurfaceRef s);
size_t IOSurfaceGetElementHeight(IOSurfaceRef s);
size_t IOSurfaceGetAllocSize(IOSurfaceRef s);
uint32_t IOSurfaceGetPixelFormat(IOSurfaceRef s);
void *IOSurfaceGetBaseAddress(IOSurfaceRef s);
size_t IOSurfaceGetPlaneCount(IOSurfaceRef s);
size_t IOSurfaceGetWidthOfPlane(IOSurfaceRef s, size_t plane);
size_t IOSurfaceGetHeightOfPlane(IOSurfaceRef s, size_t plane);
size_t IOSurfaceGetBytesPerRowOfPlane(IOSurfaceRef s, size_t plane);
size_t IOSurfaceGetBytesPerElementOfPlane(IOSurfaceRef s, size_t plane);
void *IOSurfaceGetBaseAddressOfPlane(IOSurfaceRef s, size_t plane);
IOReturn IOSurfaceLock(IOSurfaceRef s, IOOptionBits options, uint32_t *seed);
IOReturn IOSurfaceUnlock(IOSurfaceRef s, IOOptionBits options, uint32_t *seed);
#ifdef __cplusplus
}
#endif
#endif
