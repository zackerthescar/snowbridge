/* Who hands zero pixels to glTexImage2D, and who was supposed to fill them?  (Core Image bug 2)
 * Run in the SL guest:  sudo dtrace -x ustackframes=40 -s ci_trace.d -p <pid of "CIWAIT=20 python cifilters.py ...">
 * Probes the replacement GL library, IOSurface and GL calls of that process. */
#pragma D option quiet
#pragma D option bufsize=64m
#pragma D option switchrate=50hz
#pragma D option defaultargs
self uint64_t cur;

pid$target:libVIMPassthroughOpenGL.dylib:glTexImage2D:entry,
pid$target:libVIMPassthroughOpenGL.dylib:glTexSubImage2D:entry
/arg8 != 0/
{
    this->sub = (probefunc == "glTexSubImage2D");
    this->w = this->sub ? arg4 : arg3;  this->h = this->sub ? arg5 : arg4;
    this->fmt = arg6;  this->type = arg7;  this->p = arg8;
    this->bpp = this->type == 0x1406 ? 16 : this->type == 0x140b ? 8 : 4;
    this->n = this->w * this->h * this->bpp;
    this->z = 0;
    this->z += *(uint64_t *)copyin(this->p, 8) != 0;
    this->z += *(uint64_t *)copyin(this->p + ((this->n / 7) & ~7), 8) != 0;
    this->z += *(uint64_t *)copyin(this->p + ((this->n / 3) & ~7), 8) != 0;
    this->z += *(uint64_t *)copyin(this->p + ((this->n / 2) & ~7), 8) != 0;
    this->z += *(uint64_t *)copyin(this->p + ((this->n * 2 / 3) & ~7), 8) != 0;
    this->z += *(uint64_t *)copyin(this->p + ((this->n - 8) & ~7), 8) != 0;
    printf("%d [t%d c%x] %s %dx%d fmt=%x type=%x ptr=%p nonzero_samples=%d/6 target=%x\n", timestamp/1000, tid, self->cur, probefunc,
           this->w, this->h, this->fmt, this->type, this->p, this->z, arg0);
    ustack();
}

pid$target:IOSurface:IOSurfaceLock:entry { self->ls = arg0; self->lo = arg1; }
pid$target:IOSurface:IOSurfaceLock:return { printf("%d [t%d c%x] IOSurfaceLock surf=%p opt=%x -> %x\n", timestamp/1000, tid, self->cur, self->ls, self->lo, arg1); }
pid$target:IOSurface:IOSurfaceUnlock:entry { printf("%d [t%d c%x] IOSurfaceUnlock surf=%p opt=%x\n", timestamp/1000, tid, self->cur, arg0, arg1); }
pid$target:IOSurface:IOSurfaceGetBaseAddress:entry { self->bs = arg0; }
pid$target:IOSurface:IOSurfaceGetBaseAddress:return { printf("%d [t%d c%x] IOSurfaceBase surf=%p base=%p\n", timestamp/1000, tid, self->cur, self->bs, arg1); }
pid$target:IOSurface:IOSurfaceCreate:return { printf("%d [t%d c%x] IOSurfaceCreate -> %p\n", timestamp/1000, tid, self->cur, arg1); ustack(12); }

pid$target::CGLTexImageIOSurface2D:entry
{ printf("%d [t%d c%x] CGLTexImageIOSurface2D target=%x ifmt=%x %dx%d fmt=%x type=%x surf=%p\n", timestamp/1000, tid, self->cur, arg1, arg2, arg3, arg4, arg5, arg6, arg7); }

pid$target:libVIMPassthroughOpenGL.dylib:glReadPixels:entry { printf("%d [t%d c%x] glReadPixels x=%d y=%d %dx%d fmt=%x type=%x dst=%p\n", timestamp/1000, tid, self->cur, arg0, arg1, arg2, arg3, arg4, arg5, arg6); ustack(10);
  self->rp = arg6; }
pid$target:libVIMPassthroughOpenGL.dylib:glReadPixels:return /self->rp/
{ printf("%d [t%d c%x] glReadPixels returned, first8=%x mid8=%x\n", timestamp/1000, tid, self->cur, *(uint64_t *)copyin(self->rp, 8), *(uint64_t *)copyin(self->rp + 524800, 8)); self->rp = 0; }
pid$target:libVIMPassthroughOpenGL.dylib:glGetTexImage:entry { printf("%d [t%d c%x] glGetTexImage target=%x fmt=%x type=%x dst=%p\n", timestamp/1000, tid, self->cur, arg0, arg2, arg3, arg4); }
pid$target:libVIMPassthroughOpenGL.dylib:glFinish:entry,
pid$target:libVIMPassthroughOpenGL.dylib:glFlush:entry { printf("%d [t%d c%x] %s\n", timestamp/1000, tid, self->cur, probefunc); }
pid$target:libVIMPassthroughOpenGL.dylib:glMapBuffer*:entry,
pid$target:libVIMPassthroughOpenGL.dylib:glBufferData*:entry { printf("%d [t%d c%x] %s target=%x %x\n", timestamp/1000, tid, self->cur, probefunc, arg0, arg1); }
pid$target:libVIMPassthroughOpenGL.dylib:glObject*APPLE:entry { printf("%d [t%d c%x] %s type=%x name=%d opt=%x\n", timestamp/1000, tid, self->cur, probefunc, arg0, arg1, arg2); }
pid$target:libVIMPassthroughOpenGL.dylib:DGRead*:entry,
pid$target:libVIMPassthroughOpenGL.dylib:DGFlush*:entry { printf("%d [t%d c%x] internal %s\n", timestamp/1000, tid, self->cur, probefunc); }

/* state around it: which framebuffer / textures / draws */
pid$target:libVIMPassthroughOpenGL.dylib:glBindFramebuffer*:entry { printf("%d [t%d c%x] %s target=%x fb=%d\n", timestamp/1000, tid, self->cur, probefunc, arg0, arg1); }
pid$target:libVIMPassthroughOpenGL.dylib:glFramebufferTexture2D*:entry { printf("%d [t%d c%x] FBOTexture target=%x att=%x textarget=%x tex=%d\n", timestamp/1000, tid, self->cur, arg0, arg1, arg2, arg3); }
pid$target:libVIMPassthroughOpenGL.dylib:glFramebufferRenderbuffer*:entry { printf("%d [t%d c%x] FBORenderbuffer rb=%d\n", timestamp/1000, tid, self->cur, arg3); }
pid$target:libVIMPassthroughOpenGL.dylib:glBindTexture:entry { printf("%d [t%d c%x] glBindTexture target=%x tex=%d\n", timestamp/1000, tid, self->cur, arg0, arg1); }
pid$target:libVIMPassthroughOpenGL.dylib:glReadBuffer:entry,
pid$target:libVIMPassthroughOpenGL.dylib:glDrawBuffer:entry { printf("%d [t%d c%x] %s %x\n", timestamp/1000, tid, self->cur, probefunc, arg0); }
pid$target:libVIMPassthroughOpenGL.dylib:glViewport:entry { printf("%d [t%d c%x] glViewport %d %d %d %d\n", timestamp/1000, tid, self->cur, arg0, arg1, arg2, arg3); }
pid$target:libVIMPassthroughOpenGL.dylib:glClear:entry { printf("%d [t%d c%x] glClear %x\n", timestamp/1000, tid, self->cur, arg0); }
pid$target:libVIMPassthroughOpenGL.dylib:glBegin:entry { printf("%d [t%d c%x] glBegin %x\n", timestamp/1000, tid, self->cur, arg0); }
pid$target:libVIMPassthroughOpenGL.dylib:glDrawArrays:entry,
pid$target:libVIMPassthroughOpenGL.dylib:glDrawElements:entry { printf("%d [t%d c%x] %s mode=%x\n", timestamp/1000, tid, self->cur, probefunc, arg0); }
pid$target:libVIMPassthroughOpenGL.dylib:glCopyTex*:entry { printf("%d [t%d c%x] %s\n", timestamp/1000, tid, self->cur, probefunc); }
pid$target::CGLCreateContext:entry,
pid$target::CGLCreatePBuffer:entry,
pid$target::CGLSetPBuffer:entry,
pid$target::CGLSetOffScreen:entry { printf("%d [t%d c%x] %s\n", timestamp/1000, tid, self->cur, probefunc); }
pid$target:GLEngine:CGLSetCurrentContext:entry { printf("%d [t%d c%x] SetCurrent cgl=%p\n", timestamp/1000, tid, self->cur, arg0); }
pid$target:GLEngine:gliCreateContextWithShared:entry { printf("%d [t%d c%x] gliCreateContextWithShared share=%p\n", timestamp/1000, tid, self->cur, arg3); }
pid$target:GLEngine:gliAttachDrawable*:entry { printf("%d [t%d c%x] gliAttachDrawable\n", timestamp/1000, tid, self->cur); }
pid$target:libVIMPassthroughOpenGL.dylib:DGMakeCurrent*:entry { self->cur = arg0; printf("%d [t%d c%x] %s ctx=%p\n", timestamp/1000, tid, self->cur, probefunc, arg0); }
