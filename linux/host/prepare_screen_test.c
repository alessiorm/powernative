// prepare_screen.c on the build machine: clang -Ilinux/host linux/host/prepare_screen_test.c linux/host/prepare_screen.c -lSDL3 -o /tmp/t && /tmp/t [picture.bmp]
#include "prepare_screen.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static int bad; 
#define CK(x) do{ if(!(x)){bad++;printf("FAIL %s\n",#x);} }while(0)
static char b[64]; static const char*C(int d,int t){prep_state s={d,t,0};prep_count(&s,b,64);return b;} static const char*L(int l){prep_state s={0,1,l};prep_left(&s,b,64);return b;}
int main(int c,char**v){ prep_state s; prep_pic p;
 CK(!prep_parse("",&s)); CK(!prep_parse("1 2",&s)); CK(!prep_parse("1 0 3",&s)); CK(!prep_parse("1 2 3 4",&s)); CK(!prep_parse(NULL,&s));
 CK(prep_parse("9 5 -7",&s)&&s.done==5&&s.left==-1);
 CK(!strcmp(C(812,1875),"812 of 1,875")); CK(!strcmp(C(1005,8192),"1,005 of 8,192"));
 CK(!strcmp(L(-1),"Working out the time left")); CK(!strcmp(L(9),"Almost done")); CK(!strcmp(L(38),"About 40 s left")); CK(!strcmp(L(95),"About 2 min left"));
 CK(!prep_draw(&s,400,180,&p)&&!p.px);
 int sz[][2]={{460,190},{1280,720},{1920,1080},{1080,1920},{3840,2160}};
 for(int i=0;i<5;i++){ prep_parse("812 1875 38",&s); CK(prep_draw(&s,sz[i][0],sz[i][1],&p)); CK(p.w<=sz[i][0]&&p.h<=sz[i][1]&&p.bw>0);
  float x=(sz[i][0]-p.w)/2+p.bx+p.bw/2,y=(sz[i][1]-p.h)/2+p.by+p.bh/2; CK(prep_on_skip(&p,sz[i][0],sz[i][1],x,y)); CK(!prep_on_skip(&p,sz[i][0],sz[i][1],x,y+p.bh)); CK(!prep_on_skip(&p,sz[i][0],sz[i][1],0,0));
  int lit=0; for(int k=0;k<p.w*p.h;k++) lit+=p.px[4*k]>100; CK(lit>100);
  if(i==2&&c>1){SDL_Surface*q=SDL_CreateSurfaceFrom(p.w,p.h,SDL_PIXELFORMAT_RGBA32,p.px,p.w*4);SDL_SaveBMP(q,v[1]);} free(p.px);}
 CK(prep_draw(NULL,1920,1080,&p)&&!p.bw&&!prep_on_skip(&p,1920,1080,960,540)); free(p.px);

 { prep_eta e={0}; prep_state q={1337,2537,1}; CK(prep_eta_left(&e,100,&q)==-1);   // a burst before the first answer, then 24 a second
  int l=0; for(double t=0.25;t<=20;t+=0.25){ q.done=1337+(int)(24*t); l=prep_eta_left(&e,100+t,&q); if(t<3)CK(l==-1); else CK(l>0&&abs(l-(int)((2537-q.done)/24.0))<=4); }
  for(double t=20;t<=40;t+=0.25) l=prep_eta_left(&e,100+t,&q);
  CK(l==-1); q.done=2537; CK(prep_eta_left(&e,141,&q)==0); }   // nothing made for a whole window; done
 { prep_eta e={0}; prep_state q={0,3000,-1}; int l=0; for(double t=0;t<=30;t+=0.25){ q.done=t<10?(int)(100*t):1000+(int)(10*(t-10)); l=prep_eta_left(&e,t,&q);} CK(abs(l-180)<=5); }   // fast, then slow: the fast part is forgotten
 printf("%s\n",bad?"FAILED":"all passed"); return bad; }
