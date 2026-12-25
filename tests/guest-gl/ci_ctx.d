/* Which contexts are created during the renders, with which share context, by whom. */
#pragma D option quiet
pid$target::CGLCreateContext:entry { self->pf = arg0; self->sh = arg1; self->out = arg2;
    printf("%s`CGLCreateContext(pf=%p, share=%p)\n", probemod, arg0, arg1); ustack(14); }
pid$target::CGLCreateContext:return /self->out/ { printf("  -> %s returns err=%d ctx=%p\n", probemod, arg1, *(uint64_t *)copyin(self->out, 8)); self->out = 0; }
pid$target::CGLCreatePBuffer:entry { printf("CGLCreatePBuffer %dx%d\n", arg0, arg1); ustack(8); }
pid$target::CGLSetPBuffer:entry { printf("CGLSetPBuffer ctx=%p\n", arg0); }
pid$target:libVIMPassthroughOpenGL.dylib:DGCreateContext:entry { printf("DGCreateContext(shared=%p)\n", arg1); }
pid$target:libVIMPassthroughOpenGL.dylib:DGCreateContext:return { printf("  DGCreateContext -> %p\n", arg1); }
pid$target:GLEngine:gliCreateContext*:entry { printf("%s(share=%p)\n", probefunc, arg2); }
pid$target:libVIMPassthroughOpenGL.dylib:glReadPixels:entry /arg5 == 0x8035/ { printf("BGRA glReadPixels\n"); }
pid$target:libVIMPassthroughOpenGL.dylib:DGMakeCurrentMode:entry { self->cur = arg0; }
pid$target:libVIMPassthroughOpenGL.dylib:glBindFramebufferEXT:entry /arg1 == 2/ { printf("glBindFramebuffer 2 (the reading one) with current DG ctx=%p\n", self->cur); }
