#define _Bool_ _Bool
#include "shared.h"
int H h_bool(_Bool b, short s, unsigned char c, signed char d){ return (b?10000:0)+s*100+c*10+d; }
int H h_many(int a,int b,int c,int d,int e,int f,int g,int h, char i, short j, int k, float l, double m, _Bool n){ return a+b+c+d+e+f+g+h+i*10+j+k*100+(int)(l*2)+(int)(m*4)+(n?100000:0); }
int H h_structs(s8 a, s16 b, s28 c, f3 d, s3 e){ int t=0; for(int i=0;i<7;i++) t+=c.v[i]; return a.a+a.b*10+(int)b.a*100+(int)(b.b*1000)+t*10000+(int)(d.x+d.y+d.z)*1000000+(e.c[0]+e.c[1]+e.c[2])*10000000; }
s28 H h_ret28(int x){ s28 r; for(int i=0;i<7;i++) r.v[i]=x+i; return r; }
s16 H h_ret16(int x){ s16 r={x*100,x+.5}; return r; }
f3 H h_retf3(float x){ f3 r={x,x*2,x*4}; return r; }
s8 H h_ret8(int x){ s8 r={x,x*1000}; return r; }
int H h_va(int n, ...){ __builtin_ms_va_list l; __builtin_ms_va_start(l,n); double t=0; for(int i=1;i<=n;i++) t=t*2+(i%3==2?__builtin_va_arg(l,double):i%3==0?(double)__builtin_va_arg(l,long long):__builtin_va_arg(l,int)); __builtin_ms_va_end(l); return (int)(t*2); }
double H h_flt(float a,double b,float c,double d,float e,double f,float g,double h,float i,double j){ return a+b*2+c*3+d*4+e*5+f*6+g*7+h*8+i*9+j*10; }
_Bool H h_retbool(int x){ return x&2; }
short H h_retshort(int x){ return (short)x; }
int H h_callback(cb f){ s28 z={{0,0,0,0,0,0,70}}; f3 w={1,2,3}; volatile int k=1; return f(k,-3,1,2,3,4,5,6,7,-8,z,w); }
int H h_uses_game(int x){ int r=0; if(g_retbool(x)) r+=1000; if(g_retbool(x+1)) r+=1; r+=g_retshort(x)*10; r+=g_retuc(x)*100000; return r; }
