/* Guest-side probe: create a CGL context on the main display, print GL_VENDOR/RENDERER/VERSION, draw+readback a triangle.
 * Build (host): . .build/toolchain/env.sh; sb-cc -arch x86_64 -framework OpenGL -framework ApplicationServices tests/device/glprobe.c -o glprobe */
#include <stdio.h>
#include <stdlib.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <ApplicationServices/ApplicationServices.h>
int main(void){
  printf("CGDisplayUsesOpenGLAcceleration(main)=%d  main display %zux%zu\n",(int)CGDisplayUsesOpenGLAcceleration(CGMainDisplayID()),CGDisplayPixelsWide(CGMainDisplayID()),CGDisplayPixelsHigh(CGMainDisplayID()));
  CGLPixelFormatAttribute a[]={kCGLPFAAccelerated,kCGLPFAColorSize,(CGLPixelFormatAttribute)24,kCGLPFADepthSize,(CGLPixelFormatAttribute)16,
      kCGLPFAAllowOfflineRenderers,(CGLPixelFormatAttribute)0};
  CGLPixelFormatObj pf=NULL; GLint n=0; CGLError e=CGLChoosePixelFormat(a,&pf,&n);
  printf("ChoosePixelFormat err=%d n=%d\n",e,n); if(e||!pf) return 1;
  CGLContextObj c=NULL; e=CGLCreateContext(pf,NULL,&c); printf("CreateContext err=%d\n",e); if(e||!c) return 2;
  CGLSetCurrentContext(c);
  printf("GL_VENDOR=%s\nGL_RENDERER=%s\nGL_VERSION=%s\n",glGetString(GL_VENDOR),glGetString(GL_RENDERER),glGetString(GL_VERSION));
  GLuint fb=0,rb=0; glGenFramebuffersEXT(1,&fb); glBindFramebufferEXT(GL_FRAMEBUFFER_EXT,fb);
  glGenRenderbuffersEXT(1,&rb); glBindRenderbufferEXT(GL_RENDERBUFFER_EXT,rb); glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT,GL_RGBA8,64,64);
  glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT,GL_COLOR_ATTACHMENT0_EXT,GL_RENDERBUFFER_EXT,rb);
  printf("fbo status=0x%x\n",glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT));
  glViewport(0,0,64,64); glClearColor(0.f,0.f,1.f,1.f); glClear(GL_COLOR_BUFFER_BIT);
  glColor3f(1.f,0.f,0.f); glBegin(GL_TRIANGLES); glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(-1,1); glEnd();
  unsigned char p[2][4]; glReadPixels(8,8,1,1,GL_RGBA,GL_UNSIGNED_BYTE,p[0]); glReadPixels(56,56,1,1,GL_RGBA,GL_UNSIGNED_BYTE,p[1]);
  printf("pixel(8,8)=%d,%d,%d,%d (expect red)  pixel(56,56)=%d,%d,%d,%d (expect blue)  glError=0x%x\n",p[0][0],p[0][1],p[0][2],p[0][3],p[1][0],p[1][1],p[1][2],p[1][3],glGetError());
  return 0; }
