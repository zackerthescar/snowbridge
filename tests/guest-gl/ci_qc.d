/* QuartzCore accel buffer/context bookkeeping (10.6.3 x86_64 field offsets from disassembly).
 * buffer: 0x28 FBO texture, 0x38 share context used for the texture, 0x40 pbuffer, 0x57 flags (0x10 FBOs dropped, 0x20 attached)
 * context: 0x20 fe_gl, 0xd8 CGL context, 0xe8 share context, 0xf0 busy, 0xf8 attached buffer, 0x100 slot */
#pragma D option quiet
self uint64_t b;
pid$target:QuartzCore:fe_accel_buffer_attach_:entry {
  this->b = arg0; this->c = arg2;
  printf("@%d attach_ buf=%p slot=%d ctx=%p | buf tex=%d share=%p pbuf=%p flags=%x | ctx cgl=%p share=%p busy=%d attached=%p\n", timestamp, arg0, arg1, arg2,
    *(uint32_t *)copyin(this->b+0x28,4), *(uint64_t *)copyin(this->b+0x38,8), *(uint64_t *)copyin(this->b+0x40,8), *(uint8_t *)copyin(this->b+0x57,1),
    *(uint64_t *)copyin(this->c+0xd8,8), *(uint64_t *)copyin(this->c+0xe8,8), *(uint8_t *)copyin(this->c+0xf0,1), *(uint64_t *)copyin(this->c+0xf8,8)); self->b = arg0; }
pid$target:QuartzCore:fe_accel_buffer_attach_:return /self->b/ { printf("@%d    after attach_: tex=%d share=%p flags=%x\n", timestamp,
    *(uint32_t *)copyin(self->b+0x28,4), *(uint64_t *)copyin(self->b+0x38,8), *(uint8_t *)copyin(self->b+0x57,1)); self->b = 0; }
pid$target:QuartzCore:fe_accel_context_:entry { printf("@%d accel_context_(fmt=%x pixfmt=%p share=%p)\n", timestamp, arg1, arg2, arg3); }
pid$target:QuartzCore:fe_accel_context_:return { printf("@%d    -> ctx %p cgl=%p\n", timestamp, arg1, arg1 ? *(uint64_t *)copyin(arg1+0xd8,8) : 0); }
pid$target:QuartzCore:fe_accel_buffer_drop_fbos:entry { printf("@%d drop_fbos buf=%p tex=%d share=%p\n", timestamp, arg0, *(uint32_t *)copyin(arg0+0x28,4), *(uint64_t *)copyin(arg0+0x38,8)); }
pid$target:QuartzCore:fe_accel_texture_buffer:entry { printf("@%d texture_buffer buf=%p flags=%x tex=%d\n", timestamp, arg0, *(uint8_t *)copyin(arg0+0x57,1), *(uint32_t *)copyin(arg0+0x28,4)); ustack(6); }
pid$target:QuartzCore:fe_accel_buffer_read_bitmap:entry { printf("@%d read_bitmap buf=%p tex=%d share=%p flags=%x\n", timestamp, arg0, *(uint32_t *)copyin(arg0+0x28,4), *(uint64_t *)copyin(arg0+0x38,8), *(uint8_t *)copyin(arg0+0x57,1)); }
pid$target:QuartzCore:fe_buffer_ensure_bitmap:entry { printf("@%d ensure_bitmap buffer=%p\n", timestamp, arg0); ustack(8); }
pid$target:QuartzCore:fe_accel_buffer_detach:entry { printf("@%d detach buf=%p ctx=%p\n", timestamp, arg0, arg1); }
pid$target:QuartzCore:fe_accel_buffer_new:return { printf("@%d buffer_new -> %p\n", timestamp, arg1); }
pid$target:QuartzCore:accel_buffer_last_unref:entry { printf("@%d last_unref buf=%p\n", timestamp, arg0); }
pid$target:QuartzCore:fe_accel_context_new*:entry { printf("@%d %s(%p %p)\n", timestamp, probefunc, arg0, arg1); }
pid$target:QuartzCore:fe_accel_buffer_release_textures_:entry { printf("@%d release_textures_ buf=%p tex=%d c55=%d flags=%x gl=%p\n", timestamp, arg0, *(uint32_t *)copyin(arg0+0x28,4), *(uint8_t *)copyin(arg0+0x55,1), *(uint8_t *)copyin(arg0+0x57,1), arg1); self->rb = arg0; }
pid$target:QuartzCore:fe_accel_buffer_release_textures_:return /self->rb/ { printf("@%d    after release_textures_: tex=%d\n", timestamp, *(uint32_t *)copyin(self->rb+0x28,4)); self->rb = 0; }
pid$target:QuartzCore:fe_accel_buffer_retain_textures:entry { printf("@%d retain_textures buf=%p tex=%d c55=%d\n", timestamp, arg0, *(uint32_t *)copyin(arg0+0x28,4), *(uint8_t *)copyin(arg0+0x55,1)); }
pid$target:QuartzCore:fe_accel_buffer_clear:entry { printf("@%d clear buf=%p\n", timestamp, arg0); }
pid$target:QuartzCore:fe_accel_texture_buffer:return { printf("@%d    texture_buffer returns %d\n", timestamp, (int)arg1 & 0xff); }
pid$target:QuartzCore:fe_gl_texture_accel:return { printf("@%d    fe_gl_texture_accel returns %d\n", timestamp, (int)arg1); }
pid$target::CGLTexImagePBuffer:entry { printf("@%d %s`CGLTexImagePBuffer(ctx=%p pbuf=%p src=%x)\n", timestamp, probemod, arg0, arg1, arg2); }
pid$target::CGLTexImagePBuffer:return { printf("@%d    %s`CGLTexImagePBuffer -> %d\n", timestamp, probemod, (int)arg1); }
pid$target:GLEngine:VIMDispatch_tex_image_pbuffer*:entry { printf("@%d %s\n", timestamp, probefunc); }
pid$target:GLEngine:gliSetInteger:entry /arg1 == 0x3e5/ { self->si = 1; this->a = (uint32_t *)copyin(arg2, 32);
  printf("@%d gliSetInteger(c=%p,0x3e5) a: surf/id=%x target=%x ifmt=%x w=%d h=%d type=%x source=%x mip=%d\n", timestamp, arg0, this->a[0], this->a[1], this->a[2], this->a[3], this->a[4], this->a[5], this->a[6], this->a[7]); }
pid$target:GLEngine:gliSetInteger:return /self->si/ { printf("@%d    gliSetInteger -> %d\n", timestamp, (int)arg1); self->si = 0; }
pid$target:GLEngine:VIM*:entry /self->si/ { printf("@%d      %s\n", timestamp, probefunc); }
pid$target:GLEngine:VIM*:return /self->si/ { printf("@%d      %s ret %x\n", timestamp, probefunc, arg1); }
pid$target:libVIMPassthroughOpenGL.dylib:DG*:entry /self->si/ { printf("@%d        %s\n", timestamp, probefunc); }
pid$target:libVIMPassthroughOpenGL.dylib:DG*:return /self->si/ { printf("@%d        %s ret %x\n", timestamp, probefunc, arg1); }
pid$target::IOConnectCall*Method:entry /self->si/ { printf("@%d        IOConnectCallMethod sel=%d\n", timestamp, arg1); }
pid$target::IOConnectCall*Method:return /self->si/ { printf("@%d        IOConnectCallMethod -> %x\n", timestamp, arg1); }
pid$target::IOServiceOpen:return /self->si/ { printf("@%d        IOServiceOpen -> %x\n", timestamp, arg1); }
pid$target:OpenGL:CGLTexImagePBuffer:entry { this->p = arg1; printf("@%d pbuffer struct: +8=%x +c=%x +10=%x +14=%x +18=%d +1c=%d\n", timestamp, *(uint32_t*)copyin(this->p+8,4), *(uint32_t*)copyin(this->p+0xc,4), *(uint32_t*)copyin(this->p+0x10,4), *(uint32_t*)copyin(this->p+0x14,4), *(uint32_t*)copyin(this->p+0x18,4), *(uint32_t*)copyin(this->p+0x1c,4)); }
pid$target:OpenGL:CGLTexImagePBuffer:entry { this->priv = *(uint64_t*)copyin(arg0+0x17e8,8); this->n = *(int16_t*)copyin(this->priv+0x82,2); this->tab = *(uint64_t*)copyin(this->priv+0x78,8); printf("@%d screens=%d current=%d\n", timestamp, this->n, *(int16_t*)copyin(this->priv+0x80,2));
  this->e0 = this->tab + 0*0x17f8; this->f0 = 0 < this->n ? *(uint64_t*)copyin(*(uint64_t*)copyin(this->e0+0x10,8)+0x48,8) : 0; this->g0 = 0 < this->n ? *(uint64_t*)copyin(this->e0,8) : 0;
  this->e1 = this->tab + 1*0x17f8; this->f1 = 1 < this->n ? *(uint64_t*)copyin(*(uint64_t*)copyin(this->e1+0x10,8)+0x48,8) : 0; this->g1 = 1 < this->n ? *(uint64_t*)copyin(this->e1,8) : 0;
  this->e2 = this->tab + 2*0x17f8; this->f2 = 2 < this->n ? *(uint64_t*)copyin(*(uint64_t*)copyin(this->e2+0x10,8)+0x48,8) : 0; this->g2 = 2 < this->n ? *(uint64_t*)copyin(this->e2,8) : 0;
  printf("@%d screen0 gli=%p set_integer=%p screen1 gli=%p set_integer=%p\n", timestamp, this->g0, this->f0, this->g1, this->f1); }
pid$target:OpenGL:CGLTexImagePBuffer:entry { self->tp = 1; }
pid$target:OpenGL:CGLTexImagePBuffer:return { self->tp = 0; }
pid$target::gliSetInteger:entry /self->tp/ { printf("@%d %s`gliSetInteger(c=%p key=%x)\n", timestamp, probemod, arg0, arg1); }
pid$target::gliSetInteger:return /self->tp/ { printf("@%d    %s`gliSetInteger -> %d\n", timestamp, probemod, (int)arg1); }
