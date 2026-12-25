/* Which OpenCL calls does a process make (Quartz Composer / GL sharing)? */
#pragma D option quiet
pid$target:OpenCL:cl[A-Z]*:entry { printf("%s(%x, %x, %x)\n", probefunc, arg0, arg1, arg2); }
pid$target:OpenCL:clCreateContext*:entry { this->p = arg0; ustack(6);
  printf("props %x %x %x %x\n", this->p ? *(uint64_t*)copyin(this->p,8) : 0, this->p ? *(uint64_t*)copyin(this->p+8,8) : 0, this->p ? *(uint64_t*)copyin(this->p+16,8) : 0, arg1); self->err = arg5; }
pid$target:OpenCL:clCreateContext*:return /self->err/ { printf("   -> ctx %p err=%d\n", arg1, *(int32_t*)copyin(self->err,4)); self->err = 0; }
pid$target:OpenCL:clGet*:return { printf("   %s -> %d\n", probefunc, (int)arg1); }
