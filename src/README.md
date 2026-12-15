# Firmware for Cheapolino

Right now, there is only one file. No libraries are needed.

**V1.0** uses no Arduino core functions (own software serial, sleep and interrupt
handling). It compiles with ATTinyCore (ATtiny45/85, 8 MHz internal,LTO enabled, millis disabled)
or with plain avr-gcc:

    avr-g++ -mmcu=attiny85 -DF_CPU=8000000UL -Os -x c++ -o Cheapolino.elf Cheapolino.ino

The JQ8400 mixes up commands that come too fast, so every command is followed by a
100ms pause (`CMD_GAP`). `SOFT_START` can be switched off at the top of the sketch.
