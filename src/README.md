# Firmware for Cheapolino

Right now, there is only one file. No libraries are needed.

**V1.0** uses no Arduino core functions (own software serial, sleep and interrupt
handling). It compiles with ATTinyCore (ATtiny45/85, 8 MHz internal, B.O.D. 2.7V)
or with plain avr-gcc:

    avr-g++ -mmcu=attiny85 -DF_CPU=8000000UL -Os -x c++ -o Cheapolino.elf Cheapolino.ino

The JQ8400 mixes up commands that come too fast, so every command is followed by a
100ms pause (`CMD_GAP`). `SOFT_START` can be switched off at the top of the sketch.

**Set B.O.D. to 2.7V** ("Burn bootloader" writes the fuses). C1 keeps the ATtiny
powered for minutes after the batteries are removed. Without the brown-out detector
it gets no clean reset when they are put back in and may not start at all.
The firmware switches the B.O.D. off in every sleep, so it costs no current while
sleeping (ATtiny85 revision C, ATtiny45 revision D and newer).
