/* 5x7 pixel font. GPL-3.0. */
#pragma once
#include <stdint.h>

#define FONT_FIRST 32 /* space */
#define FONT_LAST  95 /* '_' ; lower case is drawn as upper case */
#define FONT_W     5
#define FONT_H     7

extern const uint8_t font5x7[FONT_LAST - FONT_FIRST + 1][7];
