# Firmware for Cheapolino

Right now, there is only one file. No libraries are needed.

**V2.0** uses no Arduino core functions (own software serial, sleep and interrupt
handling). It compiles with ATTinyCore (ATtiny45/85, 8 MHz internal, B.O.D. disabled)
or with plain avr-gcc:

    avr-g++ -mmcu=attiny85 -DF_CPU=8000000UL -Os -x c++ -o Cheapolino.elf Cheapolino.ino

Options like `SOFT_START` and `FADE_IN` can be switched off at the top of the sketch
to compare the crackling with and without them.
