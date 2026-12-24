// Calls in both directions between game code (game.cpp, built as the game is) and host code (host.c, built as the
// runtime is): narrow integers, more arguments than registers, structures by value and returned, variadics, callbacks.
#ifdef GAME
#define H
#else
#define H __attribute__((ms_abi))
#endif
typedef struct { int a,b; } s8; typedef struct { long long a; double b; } s16; typedef struct { int v[7]; } s28; typedef struct { float x,y,z; } f3; typedef struct { char c[3]; } s3;
#ifdef __cplusplus
extern "C" {
#endif
int H h_bool(_Bool_ b, short s, unsigned char c, signed char d);
int H h_many(int a,int b,int c,int d,int e,int f,int g,int h, char i, short j, int k, float l, double m, _Bool_ n);
int H h_structs(s8 a, s16 b, s28 c, f3 d, s3 e);
s28 H h_ret28(int x); s16 H h_ret16(int x); f3 H h_retf3(float x); s8 H h_ret8(int);
int H h_va(int n, ...);
double H h_flt(float a,double b,float c,double d,float e,double f,float g,double h,float i,double j);
_Bool_ H h_retbool(int); short H h_retshort(int);
typedef int (H *cb)(_Bool_ b, short s, int a,int b2,int c,int d,int e,int f,char g,short h, s28 z, f3 w);
int H h_callback(cb f);
_Bool_ H g_retbool(int x); short H g_retshort(int x); unsigned char H g_retuc(int x);
int H h_uses_game(int x);
int H game_test(int which);
#ifdef __cplusplus
}
#endif
