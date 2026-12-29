#ifndef _MOCK_EPD_H_
#define _MOCK_EPD_H_
#include <stdint.h>
#define WHITE 0xFF
#define BLACK 0x00
void Paint_Clear(uint8_t Color);
void Paint_SetPixel(uint16_t Xpoint, uint16_t Ypoint, uint16_t Color);
void EPD_ShowChar(uint16_t x, uint16_t y, uint16_t chr, uint16_t size1, uint16_t color);
#endif
