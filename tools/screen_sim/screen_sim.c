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
app_mode_t app_radio_user(void){return APP_MODE_SCAN;}
#include "scanner.h"
#include "power.h"
#include <math.h>
static float sim_sweep[SCAN_POINTS]; static uint8_t sim_fall[SCAN_ROWS][SCAN_POINTS];
bool scanner_get_sweep(float*o,uint32_t*n){memcpy(o,sim_sweep,sizeof sim_sweep);if(n)*n=5;return true;}
const uint8_t*scanner_waterfall_row(unsigned k){return k<SCAN_ROWS?sim_fall[k]:NULL;}
unsigned scanner_get_signals(recog_result_t*o,unsigned m){recog_result_t r[3]={{{5650,5666,5658,-35,6},{0},SIG_ANALOG},{{5728,5748,5738,-52,0.5f},{0},SIG_DJI},{{5757,5773,5765,-60,0.5f},{0},SIG_WIFI_IDLE}};unsigned n=m<3?m:3;memcpy(o,r,n*sizeof r[0]);return n;}
void recog_label(const recog_result_t*r,char*o,unsigned n){const char*t[]={"?","ANALOG R1","DJI","HDZERO","DIGITAL","WIFI 153","WIFI 153 IDLE"};snprintf(o,n,"%s",t[r->kind]);}
static power_cfg_t sim_pc={true,-20.0f,40.0f};
void power_get(power_cfg_t*c){*c=sim_pc;}
float power_dbm(unsigned r){return r/NODE_RSSI_PER_DB+NODE_RSSI_FLOOR_DBFS+sim_pc.offset_db+sim_pc.atten_db;}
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
  /* A sweep: noise, an analog carrier on R1, a wide flat digital block, Wi-Fi at 5765. */
  for(int k=0;k<SCAN_POINTS;k++){float m=SCAN_START_MHZ+k, d=-88+3*sinf(k*1.7f);
    d=fmaxf(d,-35-0.9f*fabsf(m-5658)*fabsf(m-5658)/4); if(m>5728&&m<5748)d=fmaxf(d,-52); if(fabsf(m-5765)<9)d=fmaxf(d,-60);
    sim_sweep[k]=d; for(int r=0;r<SCAN_ROWS;r++){float e=d+((r*7+k)%5)-2; if(fabsf(m-5765)<9&&(r%3))e=-88; sim_fall[r][k]=scanner_level(e);} }
  sim_pc.offset_db=19.3f; sweep_copy=malloc(SCAN_POINTS*sizeof(float));
  const char*n[]={"race","s1","s2","p1","c1","t2","m1","m2"};
  for(int s=0;s<8;s++){display_frame(BG,painters[s],&v);char f[32];sprintf(f,"%s.ppm",n[s]);save(f);}
}
