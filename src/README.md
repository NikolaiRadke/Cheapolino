# Firmware for Cheapolino

Right now, there is only one file. No libraries are needed.

**V1.0** uses no Arduino core functions (own software serial, sleep and interrupt
handling). It compiles with ATTinyCore (ATtiny45/85, 8 MHz internal,LTO enabled, millis disabled)
or with plain avr-gcc:

    avr-g++ -mmcu=attiny85 -DF_CPU=8000000UL -Os -x c++ -o Cheapolino.elf Cheapolino.ino

The JQ8400 mixes up commands that come too fast, so every command is followed by a
100ms pause (`CMD_GAP`). `SOFT_START` is disabled by default, because C1 sits between VCC and GND (minus at the MOSFET source, not switched). Enable it at the top of the sketch only if C1 is placed across the JQ8400 (VCC to the switched module GND).

Fuses: 8 MHz internal, B.O.D. 2.7V. The firmware turns B.O.D. off during sleep (BODS, ATtiny85 rev. C and newer), so it costs no extra current. Burn the "bootloader" once to set the fuses, then upload the sketch.
