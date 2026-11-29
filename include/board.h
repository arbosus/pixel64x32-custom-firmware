#pragma once
// GeekMagic Pixel64x32 HUB75 wiring.
// Recovered from the stock firmware image (V1.0.19, file offset 0xAB0C):
//   19 1a 1b 0e 0c 0d 17 13 05 11 ff 04 0f 10
// i.e. {R1,G1,B1,R2,G2,B2,A,B,C,D,E,LAT,OE,CLK}

#define PIN_R1   25
#define PIN_G1   26
#define PIN_B1   27
#define PIN_R2   14
#define PIN_G2   12
#define PIN_B2   13
#define PIN_A    23
#define PIN_B    19
#define PIN_C     5
#define PIN_D    17
#define PIN_E    -1   // 1/16 scan panel, no E line
#define PIN_LAT   4
#define PIN_OE   15
#define PIN_CLK  16

#define PANEL_W  64
#define PANEL_H  32
#define PANEL_CHAIN 1

#ifndef BUTTON_PIN
#define BUTTON_PIN -1
#endif

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif
