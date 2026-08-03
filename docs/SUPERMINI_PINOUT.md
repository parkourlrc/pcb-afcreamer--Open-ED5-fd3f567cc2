# ESP32-H2 SuperMini Pinout Reference

Source: manufacturer pinout image for the H4 SuperMini, read 2026-06-15.

This file records the pinout read from the H4 SuperMini image. The image shows two outer 1x9 header rows. GPIO22, GPIO25, GPIO26, and GPIO27 are extra internal holes on the module, not part of either 1x9 socket row.

## H4 SuperMini Outer 1x9 Rows

Orientation used for this table: USB connector at the top of the module, component side visible, matching the source image.

### GPIO Row

| Header position | Pin | Functions shown on image |
| --- | --- | --- |
| 1 | GP24 | U0TXD, PWM, FSPICS2 |
| 2 | GP23 | U0RXD, PWM, FSPICS1 |
| 3 | GP0 | PWM, FSPIQ |
| 4 | GP1 | PWM, ADC1_CH0, FSPICS0 |
| 5 | GP2 | PWM, ADC1_CH1, MTMS, FSPIWP |
| 6 | GP3 | PWM, ADC1_CH2, MTDO, FSPIHD |
| 7 | GP4 | PWM, ADC1_CH3, MTCK, FSPICLK |
| 8 | GP5 | PWM, ADC1_CH4, MTDI, FSPID |
| 9 | GP8 | PWM, LOG, onboard RGB LED |

### Power / GPIO Row

| Header position | Pin | Functions shown on image |
| --- | --- | --- |
| 1 | 5V | 5 V input |
| 2 | GND | Ground |
| 3 | 3V3 | 3.3 V |
| 4 | GP14 | PWM, XTAL_32K_N |
| 5 | GP13 | PWM, XTAL_32K_P, battery LED |
| 6 | GP12 | PWM |
| 7 | GP11 | PWM, ZCD1 |
| 8 | GP10 | PWM, ZCD2 |
| 9 | GP9 | PWM, BOOT |

## Extra Internal Holes

These are visible on the image, but they are not part of the two outer 1x9 rows used by the carrier sockets.

| Pin | Functions shown on image |
| --- | --- |
| GP26 | USB_D-, FSPICS4 |
| GP27 | USB_D+, FSPICS5 |
| GP22 | PWM |
| GP25 | PWM, FSPICS3 |

## Current Door-Opener-Mini Assumption

The current generator/silkscreen scripts use these two 1x9 rows:

| Carrier socket | Positions 1..9 |
| --- | --- |
| J1 / top | 5V, GND, 3V3, IO14, IO13, IO12, IO11, IO10, IO9 |
| J2 / bottom | IO24, IO23, IO0, IO1, IO2, IO3, IO4, IO5, IO8 |

Connected carrier nets at the time this file was written:

| Carrier pad | Net | Intended use in project |
| --- | --- | --- |
| J1 pad 2 | GND | ESP ground |
| J1 pad 3 | P3V3 | ESP 3.3 V supply |
| J1 pad 6 | IO12 | Handset output control |
| J1 pad 7 | IO11 | Door output control |
| J1 pad 8 | IO10 | Call detect/input path |

## Alignment Check

Treating GP22, GP25, GP26, and GP27 as internal holes fixes the row-count confusion. The carrier mapping now follows the H4 image pinout for the connected pins if J1 is the H4 power/GPIO row and J2 is the H4 GPIO row in the same position order. Active signals are assigned only to the outer-row pins listed as safe by ESPBoards: IO10, IO11, and IO12.

The critical connected pins are now:

- J1 pad 2 = GND
- J1 pad 3 = 3V3
- J1 pad 6 = GP12 / IO12
- J1 pad 7 = GP11 / IO11
- J1 pad 8 = GP10 / IO10

IO22 is also listed as safe by ESPBoards, but it is an internal extra hole on this module rather than one of the two 1x9 socket-row pins. Before fabrication, still check the physical module orientation against the carrier silkscreen: USB edge marker, J1/J2 row selection, and pin-1 direction must match the actual SuperMini board being plugged in.
