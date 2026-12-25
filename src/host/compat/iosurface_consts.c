/* The kIOSurface* keys are CFString constants; CFSTR() is a function call here, so they are set by a
 * constructor.  Deliberately a separate TU that does not see the header's `const` declarations. */
#include <CoreFoundation/CoreFoundation.h>
CFStringRef kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfaceBytesPerRow, kIOSurfacePixelFormat,
    kIOSurfaceAllocSize, kIOSurfaceElementWidth, kIOSurfaceElementHeight;
__attribute__((constructor)) static void sb_iosurface_constants(void)
{
    kIOSurfaceWidth = CFSTR("IOSurfaceWidth"); kIOSurfaceHeight = CFSTR("IOSurfaceHeight");
    kIOSurfaceBytesPerElement = CFSTR("IOSurfaceBytesPerElement"); kIOSurfaceBytesPerRow = CFSTR("IOSurfaceBytesPerRow");
    kIOSurfacePixelFormat = CFSTR("IOSurfacePixelFormat"); kIOSurfaceAllocSize = CFSTR("IOSurfaceAllocSize");
    kIOSurfaceElementWidth = CFSTR("IOSurfaceElementWidth"); kIOSurfaceElementHeight = CFSTR("IOSurfaceElementHeight");
}
