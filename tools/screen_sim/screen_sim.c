/* Draws every screen on the computer, with sample data, to check layouts
 * without the board. GPL-3.0. Build and run from the repository root:
 *   gcc -Itools/screen_sim -Imain -o /tmp/screen_sim tools/screen_sim/screen_sim.c main/font.c -lm
 *   (cd /tmp && ./screen_sim)   # writes race.ppm, s1.ppm, ... */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "display.h"
#include "font.h"
int64_t sim_now_us = 102600000;
static uint16_t fb[DISPLAY_H][DISPLAY_W];
void gfx_fill(int x,int y,int w,int h,uint16_t c){for(int j=y;j<y+h;j++)for(int i=x;i<x+w;i++)if(i>=0&&j>=0&&i<DISPLAY_W&&j<DISPLAY_H)fb[j][i]=c;}
void gfx_hline(int x,int y,int w,uint16_t c){gfx_fill(x,y,w,1,c);}
void gfx_vline(int x,int y,int h,uint16_t c){gfx_fill(x,y,1,h,c);}
int gfx_text_width(const char*s,int sc){int n=strlen(s);return n?n*6*sc-sc:0;}
int gfx_text(int x,int y,const char*s,uint16_t c,int sc){for(;*s;s++){int ch=*s;if(ch>=FONT_FIRST&&ch<=FONT_LAST){for(int r=0;r<7;r++)for(int b=0;b<5;b++)if(font5x7[ch-FONT_FIRST][r]&(0x10>>b))gfx_fill(x+b*sc,y+r*sc,sc,sc,c);}x+=6*sc;}return x;}
void display_frame(uint16_t bg,display_paint_fn p,void*ctx){for(int j=0;j<DISPLAY_H;j++)for(int i=0;i<DISPLAY_W;i++)fb[j][i]=bg;p(ctx);}
void display_backlight(bool on){}
esp_err_t display_init(void){return 0;}
#include "node.h"
#include "app.h"
#include "rh.h"
app_mode_t app_get_mode(void){return APP_MODE_NODE;}
uint32_t rh_last_command_ms(void){return 0;}
bool laprf_active(void){return false;}
void node_get_status(node_status_t*s){}
void node_get_cfg(node_cfg_t*c){}
uint32_t radio_rate_hz(radio_rate_t r){return 0;}
#include "ui.c"
static void save(const char*name){FILE*f=fopen(name,"wb");fprintf(f,"P6 %d %d 255\n",DISPLAY_W,DISPLAY_H);for(int j=0;j<DISPLAY_H;j++)for(int i=0;i<DISPLAY_W;i++){uint16_t c=fb[j][i];unsigned char p[3]={(c>>11)<<3,((c>>5)&63)<<2,(c&31)<<3};fwrite(p,1,3,f);}fclose(f);}
int main(void){
  /* Sample data: a race on Raceband, slot 6 off, R3 at the gate. */
  static view_t v; static const uint16_t rb[8]={5658,5695,5732,5769,5806,5843,5880,5917};
  uint8_t rs[8]={140,90,170,60,120,50,100,40};
  for(int j=0;j<8;j++){v.cfg.slot[j].mhz=rb[j];v.cfg.slot[j].enter=150;v.cfg.slot[j].exit=130;v.st.slot[j].rssi=rs[j];v.st.slot[j].laps=3+(j%2);v.st.slot[j].last_lap_ms=21400+j*900;}
  v.cfg.slot[5].mhz=0; v.cfg.min_lap_ms=5000; v.cfg.smoothing=60; v.st.running=true; v.st.racing=true; v.st.race_start_us=0; v.st.loop_us=1400; v.st.slot[2].crossing=true;
  trace=calloc(8,TRACE_W); for(int k=0;k<TRACE_W;k++){float t=k/40.0f;int val=60+(int)(110*expf(-powf(fmodf(t,2.2f)-1.1f,2)*20));trace[2*TRACE_W+k]=val;}
  v.follow=2; v.now_ms=102600;
  const char*n[]={"race","s1","s2","p1","c1","t2","m1","m2"};
  for(int s=0;s<8;s++){display_frame(BG,painters[s],&v);char f[32];sprintf(f,"%s.ppm",n[s]);save(f);}
}
