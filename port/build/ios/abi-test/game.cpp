#define GAME
#define _Bool_ bool
#include "shared.h"
static __attribute__((noinline)) int id(int x){ volatile int y=x; return y; }
extern "C" bool __attribute__((noinline)) g_retbool(int x){ return (bool)(x&1); }
extern "C" short __attribute__((noinline)) g_retshort(int x){ return (short)x; }
extern "C" unsigned char __attribute__((noinline)) g_retuc(int x){ return (unsigned char)x; }
static int mycb(bool b, short s, int a,int b2,int c,int d,int e,int f,char g,short h, s28 z, f3 w){ return b*1+s*2+a+b2+c+d+e+f+g*3+h*5+z.v[6]+(int)(w.z*4); }
extern "C" int game_test(int w){
 int q=id(0x12340000);
 switch(w){
 case 0: return h_bool((bool)((q|0x100)==0), (short)(q|7), (unsigned char)(q|0x105), (signed char)(q|0x1ff));
 case 1: return h_many(1,2,3,4,5,6,7,8,(char)(q|0x109),(short)(q|0xfff6),11,1.5f,2.25,(bool)(q!=0));
 case 2: { s8 a={1,2}; s16 b={3,4.5}; s28 c={{1,2,3,4,5,6,7}}; f3 d={1,2,3}; s3 e={{1,2,3}}; return h_structs(a,b,c,d,e);}
 case 3: { s28 a=h_ret28(id(5)); s16 b=h_ret16(id(6)); f3 c=h_retf3(2.5f); s8 d=h_ret8(id(4)); return a.v[0]+a.v[6]*10+(int)b.a+(int)(b.b*2)+(int)(c.x+c.y+c.z)+d.a+d.b; }
 case 4: return h_va(9, 1, 2.5, 3LL, 4, 5.5, 6LL, 7, 8.5, 9);
 case 5: return (int)h_flt(1,2,3,4,5,6,7,8,9,10);
 case 6: return h_retbool(q|2)*100 + h_retshort(q|0x1fffe);
 case 7: return h_callback(mycb);
 case 8: return h_uses_game(id(0x1234fffe));
 } return -1; }
