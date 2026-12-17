/* Stand-ins for ESP-IDF headers, for tools/screen_sim only. */
#pragma once
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define taskENTER_CRITICAL(x)
#define taskEXIT_CRITICAL(x)
#define pdMS_TO_TICKS(x) (x)
#define pdPASS 1
static inline int xTaskCreate(void*a,const char*b,int c,void*d,int e,void*f){return 1;}
static inline void vTaskDelay(int x){}
