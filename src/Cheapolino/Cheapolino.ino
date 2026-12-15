/*  Cheapolino V1.0 15.12.2026 - Nikolai Radke
    Sketch for budget Nokolino with JQ8400 module
    For ATtiny45/85 - set to 8 MHz | B.O.D. 2.7V | No bootloader.
    Remember to flash the "bootloader" (fuses) first!
    B.O.D. is needed: C1 keeps the ATtiny alive for minutes after removing the batteries,
    without B.O.D. there is no clean reset when they are put back in. The B.O.D. is only
    active while awake, it is switched off in every sleep (ATtiny85 revision C and newer).
    Works with ATTinyCore, but uses no core functions at all: own software serial,
    own sleep and interrupt handling. Can also be built with plain avr-gcc.

    Changes to the prototype firmware (09.07.2024):
    * Button wakes the ATtiny by pin change interrupt at any time, no polling.
    * Watchdog wakes only every 8 seconds instead of every 128ms.
    * JQ8400 is only powered while talking (plus a short keep alive time after tickling).
    * No reset/stop command at power up, equalizer "normal" instead of "rock".
    * Optional soft start of the MOSFET against crackling.
    * 100ms pause after every command, the JQ8400 mixes up fast commands.
    * All JQ8400 lines are high impedance while the module is switched off.
    * Button files are 1-40 (the prototype could play the non-existing file 0).
    * Random generator mixes in the exact duration of each button press (Timer 0 at 8MHz,
      idea from Schimpfolino). New seed at every start from the jitter of the watchdog
      oscillator against the system clock, no EEPROM needed.
    * File counting fixed (high byte * 256), music box with more than 255 files.
    * A stuck button can't drain the battery.
    * Tickling makes him angry: the next insults come sooner.
    * Volume 0 before switching off the JQ8400.
    * Too much tickling in a row: "Leave me alone!" (file 165).
    * PLAY is sent again if the JQ8400 doesn't start playing within 1s.
    * The file count is only asked once at power up (music box), the JQ8400 answers it
      much later than it is ready to play.

    1: RST | PB5  Free
    2: D3  | PB3  Power  - MOSFET Gate
    3: A2  | PB4  Busy   - 2 JQ8400
    4: GND |      GND
    5: D0  | PB0  TX     - 3 JQ8400 RX
    6: D1  | PB1  RX     - 4 JQ8400 TX
    7: D2  | PB2  Button - GND
    8: VCC        VCC
*/

#ifndef F_CPU
  #define F_CPU 8000000UL
#endif

#include <avr/io.h>
#include <avr/interrupt.h>
#include <avr/sleep.h>
#include <avr/wdt.h>
#include <util/delay.h>

//-------------------------------------------------------------------------------------------------
// User configuration
#define VOLUME           25                      // Volume 0-30
#define EQUALIZER        0                       // 0 normal | 1 pop | 2 rock | 3 jazz | 4 classic
#define TALK_MIN         5                       // Talk at random after 5 ...
#define TALK_MAX         15                      // ... to 15 minutes, 10 minutes on average
#define ANGRY_TALKS      3                       // After tickling, the next 3 insults come ...
#define ANGRY_MIN        1                       // ... faster: after 1 ...
#define ANGRY_MAX        3                       // ... to 3 minutes
#define TIRED            120                     // Minutes without tickling until "let me sleep" and deep sleep
#define KEEP_ON          20                      // Seconds the JQ8400 stays on after tickling
#define LONG_PRESS       3000                    // ms to hold the button for "let me sleep"
#define TICKLED_MAX      5                       // The 5th tickle in a row: "Leave me alone!" (0 = never)

// Optional - comment out with // to disable
#define STARTUP_BEEP                             // Say "beep" when turned on
#define BATTERY_WARNING                          // Beep before talking when battery is low
#define MUSIC_BOX                                // Count files, music box mode if not 165
#define SOFT_START                               // Switch the MOSFET on slowly - use with C1 (220-470µF)

//-------------------------------------------------------------------------------------------------
// Internal configuration
#define BUTTON_FIRST     1                       // Tickle files (laughing)
#define BUTTON_LAST      40
#define TALK_FIRST       41                      // Time event files (insulting)
#define TALK_LAST        162
#define FILE_SLEEP       163                     // "Let me sleep"
#define FILE_BEEP        164                     // "Beep"
#define FILE_ANNOYED     165                     // "Leave me alone!"
#define FILES_TOTAL      165

#define BANDGAP          1100                    // Internal reference in mV, calibrate if needed
#define VCC_WARN         3400                    // Battery warning below this voltage in mV
#define VCC_EMPTY        3200                    // JQ8400 stops working, stay quiet (3x in a row)
#define BOOT_TIME        800                     // ms the JQ8400 needs to boot before the first command
#define BOOT_POLLS       40                      // Power up: ask up to 40 times (~8s) for the file count
#define PLAY_TRIES       3                       // Send PLAY again if the JQ8400 didn't start
#define CMD_GAP          100                     // ms pause after each command, JQ8400 ALWAYS needs time
#define BUSY_LEVEL       250                     // ADC threshold of the busy line (measured: ~500-590 while playing)

#define TICK_S           8                       // Watchdog tick in seconds
#define TICKS(s)         ((uint16_t)((s) / TICK_S))

// Pins
#define PIN_TX           PB0
#define PIN_RX           PB1
#define PIN_BUTTON       PB2
#define PIN_POWER        PB3
#define PIN_BUSY         PB4
#define BUSY_ADC         2                       // PB4 = ADC2

#define BUTTON_PRESSED   (!(PINB & (1 << PIN_BUTTON)))

// JQ8400 commands
#define CMD_PLAY         0x07
#define CMD_COUNT        0x0C
#define CMD_VOLUME       0x13
#define CMD_EQ           0x1A

// Watchdog modes
#define WDT_OFF          0xFF
#define WDT_SEED         0                                      // 16ms
#define WDT_SHORT        ((1 << WDP1) | (1 << WDP0))            // 128ms
#define WDT_LONG         ((1 << WDP3) | (1 << WDP0))            // 8s

//-------------------------------------------------------------------------------------------------
// Variables
volatile bool    wdt_flag    = false;            // Set by watchdog interrupt
volatile bool    button_flag = false;            // Set by button interrupt

bool     module_on   = false;                    // JQ8400 powered
bool     asleep      = false;                    // Deep sleep, only the button wakes up
bool     empty       = false;                    // Battery empty, stay quiet
bool     music_box   = false;                    // Music box mode
uint8_t  last_file   = 0;                        // Avoid repeating the same file
uint16_t box_file    = 1;                        // Next file in music box mode
uint16_t files       = FILES_TOTAL;              // Files on the JQ8400
uint16_t keep_ticks  = 0;                        // Ticks until the JQ8400 is switched off
uint16_t talk_ticks  = 0;                        // Ticks until next time event
uint16_t tired_ticks = 0;                        // Ticks until deep sleep
uint8_t  tickled     = 0;                        // Tickles in a row, while the JQ8400 stays on
uint8_t  angry       = 0;                        // Insults left in angry mood after tickling
uint32_t rng         = 1;                        // Random number state

//-------------------------------------------------------------------------------------------------
// Helpers

static uint16_t rnd(void) {                      // Xorshift32 random number generator
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng >> 16;
}

static uint16_t rnd_range(uint16_t lo, uint16_t hi) { // Random number lo ... hi
  return lo + rnd() % (hi - lo + 1);
}

static void set_watchdog(uint8_t mode) {         // Watchdog in interrupt mode, no reset
  uint8_t value = (mode == WDT_OFF) ? 0 : ((1 << WDIE) | mode); // Calculate before the timed
  cli();                                         // sequence, it allows only 4 cycles!
  wdt_reset();
  MCUSR &= ~(1 << WDRF);
  WDTCR = (1 << WDCE) | (1 << WDE);
  WDTCR = value;
  sei();
}

static void seed(void) {                         // New seed at every start: the watchdog runs on its own
  PRR &= ~(1 << PRTIM0);                         // 128kHz RC oscillator, it jitters against the system
  TCCR0A = 0;                                    // clock. Timer 0 at 8MHz catches the jitter in its
  TCCR0B = (1 << CS00);                          // lowest bits, 32 rounds of 16ms = 0.5s.
  for (uint8_t i = 0; i < 32; i++) {
    wdt_flag = false;
    set_watchdog(WDT_SEED);
    while (!wdt_flag);
    rng = (rng << 3) ^ (rng >> 29) ^ TCNT0;      // Rotate and mix in the timer value
  }
  set_watchdog(WDT_OFF);
  wdt_flag = false;
  TCCR0B = 0;                                    // Timer 0 off again
  PRR |= (1 << PRTIM0);
  if (rng == 0) rng = 1;                         // Xorshift must never be 0
  rnd();
}

static void sleep_now(uint8_t mode) {            // Power down until watchdog or button
  set_watchdog(mode);
  set_sleep_mode(SLEEP_MODE_PWR_DOWN);
  cli();
  if (!button_flag && !wdt_flag) {               // Don't miss an interrupt
    sleep_enable();
    sleep_bod_disable();                         // No B.O.D. current while sleeping
    sei();                                       // SLEEP must follow within 3 cycles
    sleep_cpu();
    sleep_disable();
  }
  sei();
}

static uint16_t read_adc(uint8_t admux) {        // Single ADC conversion
  PRR &= ~(1 << PRADC);
  ADMUX = admux;
  ADCSRA = (1 << ADEN) | (1 << ADPS2) | (1 << ADPS1); // 125kHz ADC clock
  _delay_ms(1);                                  // Let the reference settle
  ADCSRA |= (1 << ADSC);                         // First conversion is thrown away
  while (ADCSRA & (1 << ADSC));
  ADCSRA |= (1 << ADSC);
  while (ADCSRA & (1 << ADSC));
  uint16_t result = ADC;
  ADCSRA = 0;                                    // ADC off
  PRR |= (1 << PRADC);
  return result;
}

#ifdef BATTERY_WARNING
static uint16_t read_vcc(void) {                 // VCC in mV, bandgap against VCC
  uint16_t adc = read_adc(0x0C);
  if (adc == 0) return 0;
  return (uint32_t)BANDGAP * 1024 / adc;
}
#endif

static bool busy(void) {                         // JQ8400 is playing
  return read_adc(BUSY_ADC) > BUSY_LEVEL;
}

//-------------------------------------------------------------------------------------------------
// Software serial 9600 baud 8N1 - interrupts are disabled while sending a byte

#define BIT_US 103                               // 104µs minus loop overhead

static void tx_byte(uint8_t b) {
  uint8_t sreg = SREG;
  cli();
  PORTB &= ~(1 << PIN_TX);                       // Start bit
  _delay_us(BIT_US);
  for (uint8_t i = 0; i < 8; i++) {              // Data bits, LSB first
    if (b & 1) PORTB |= (1 << PIN_TX);
    else PORTB &= ~(1 << PIN_TX);
    b >>= 1;
    _delay_us(BIT_US);
  }
  PORTB |= (1 << PIN_TX);                        // Stop bit
  _delay_us(BIT_US);
  SREG = sreg;
}

#ifdef MUSIC_BOX
static int16_t rx_byte(void) {                   // Receive one byte, -1 after 100ms timeout
  uint16_t timeout = 10000;
  while (PINB & (1 << PIN_RX)) {                 // Wait for start bit
    if (--timeout == 0) return -1;
    _delay_us(10);
  }
  uint8_t sreg = SREG;
  cli();
  _delay_us(BIT_US + BIT_US / 2);                // Middle of first data bit
  uint8_t b = 0;
  for (uint8_t i = 0; i < 8; i++) {
    b >>= 1;
    if (PINB & (1 << PIN_RX)) b |= 0x80;
    _delay_us(BIT_US);
  }
  SREG = sreg;
  return b;
}
#endif

static void jq_send(uint8_t cmd, uint8_t len, uint8_t d1, uint8_t d2) { // Send command with checksum
  uint8_t sum = 0xAA + cmd + len;
  tx_byte(0xAA);
  tx_byte(cmd);
  tx_byte(len);
  if (len > 0) { tx_byte(d1); sum += d1; }
  if (len > 1) { tx_byte(d2); sum += d2; }
  tx_byte(sum);
}

static void jq_cmd(uint8_t cmd, uint8_t len, uint8_t d1, uint8_t d2) { // Send and wait
  jq_send(cmd, len, d1, d2);
  _delay_ms(CMD_GAP);                            // Give the JQ8400 time to digest
}

#ifdef MUSIC_BOX
static uint16_t jq_count(void) {                 // Ask the JQ8400 for the number of files, 0 = no answer
  uint8_t answer[6];
  DIDR0 &= ~(1 << AIN1D);                        // Digital input on RX
  jq_send(CMD_COUNT, 0, 0, 0);                   // Answer: AA 0C 02 HH LL SUM
  for (uint8_t i = 0; i < 6; i++) {
    int16_t b = rx_byte();
    if (b < 0) { DIDR0 |= (1 << AIN1D); return 0; }
    answer[i] = b;
  }
  DIDR0 |= (1 << AIN1D);                         // RX digital input off again
  _delay_ms(CMD_GAP);
  if ((answer[0] != 0xAA) || (answer[1] != CMD_COUNT)) return 0;
  return ((uint16_t)answer[3] << 8) | answer[4];
}
#endif

//-------------------------------------------------------------------------------------------------
// JQ8400 power

static void jq_on(void) {
  if (module_on) return;
  PORTB |= (1 << PIN_TX);                        // TX idle high before the module gets power
  DDRB  |= (1 << PIN_TX);
  #ifdef SOFT_START                              // Charge the capacitor in growing pulses, 40ms
    for (uint8_t i = 1; i <= 40; i++) {
      PORTB |= (1 << PIN_POWER);
      for (uint8_t j = 0; j < i; j++) _delay_us(25);
      PORTB &= ~(1 << PIN_POWER);
      for (uint8_t j = i; j < 40; j++) _delay_us(25);
    }
  #endif
  PORTB |= (1 << PIN_POWER);                     // MOSFET fully on
  module_on = true;
  _delay_ms(BOOT_TIME);                          // JQ8400 needs time to boot
  jq_cmd(CMD_EQ, 1, EQUALIZER, 0);
  jq_cmd(CMD_VOLUME, 1, VOLUME, 0);
}

static void jq_off(void) {
  if (!module_on) return;
  jq_cmd(CMD_VOLUME, 1, 0, 0);                   // Mute first, softer switching off
  DDRB  &= ~(1 << PIN_TX);                       // TX high impedance, no current into the module
  PORTB &= ~(1 << PIN_TX);
  PORTB &= ~(1 << PIN_POWER);                    // MOSFET off
  module_on = false;
}


//-------------------------------------------------------------------------------------------------
// Playing

#define BATT_OK          0
#define BATT_LOW         1
#define BATT_EMPTY       2

static uint8_t battery(void) {                   // Check battery while the JQ8400 is OFF
  #ifdef BATTERY_WARNING
    static uint8_t state = BATT_OK;
    static uint8_t strikes = 0;
    if (module_on) return state;                 // Under load the voltage drops, keep last result
    uint16_t vcc = 0;
    for (uint8_t i = 0; i < 4; i++) vcc += read_vcc(); // Average of 4 readings
    vcc /= 4;
    if (vcc < VCC_EMPTY) {                       // Too low for the JQ8400 ...
      if (++strikes >= 3) empty = true;          // ... three times in a row: stay quiet
      return BATT_EMPTY;
    }
    strikes = 0;
    state = (vcc < VCC_WARN) ? BATT_LOW : BATT_OK;
    return state;
  #else
    return BATT_OK;
  #endif
}

static void jq_play(uint16_t file) {             // Start a file, try again if it doesn't start
  for (uint8_t tries = 0; tries < PLAY_TRIES; tries++) {
    if (tries > 0) {                             // Not ready before, settings may be lost too
      jq_cmd(CMD_EQ, 1, EQUALIZER, 0);
      jq_cmd(CMD_VOLUME, 1, VOLUME, 0);
    }
    jq_send(CMD_PLAY, 2, file >> 8, file & 0xFF);
    for (uint8_t t = 0; t < 100; t++) {          // Wait up to 1s for the busy line
      if (busy()) {
        _delay_ms(CMD_GAP);                      // Usual pause after a command
        return;
      }
      _delay_ms(8);                              // + 2ms per reading = 10ms
    }                                            // Not started: JQ8400 was not ready yet
  }
}

static void wait_busy(void) {                    // Sleep while the JQ8400 is playing
  uint16_t timeout = 4700;                       // 10 minutes in 128ms steps
  while (busy() && --timeout) {
    wdt_flag = false;
    button_flag = false;                         // Ignore tickling while talking
    sleep_now(WDT_SHORT);
  }
  _delay_ms(100);
  wdt_flag = false;
}

static void play(uint16_t file, bool warn) {     // Play file and wait until it is finished
  if (empty) return;
  uint8_t batt = battery();
  if (batt == BATT_EMPTY) return;                // Skip this one, maybe just a bad reading
  jq_on();
  if (warn && (batt == BATT_LOW)) {              // Battery low: beep first
    jq_play(FILE_BEEP);
    wait_busy();
  }
  jq_play(file);
  wait_busy();
  keep_ticks = TICKS(KEEP_ON) + 1;               // Stay on for a while, no crackling when tickled again
}

static uint8_t pick(uint8_t first, uint8_t last) { // Random file, never the same twice
  uint8_t f;
  do f = rnd_range(first, last); while (f == last_file);
  last_file = f;
  return f;
}

static void new_talk_time(void) {
  if (angry > 0) {                               // Still angry about the tickling
    angry--;
    talk_ticks = rnd_range(TICKS(ANGRY_MIN * 60), TICKS(ANGRY_MAX * 60));
  }
  else talk_ticks = rnd_range(TICKS(TALK_MIN * 60), TICKS(TALK_MAX * 60));
}

//-------------------------------------------------------------------------------------------------
// Button

static void wait_release(void) {                 // Sleep until the button is released
  uint16_t n = 0;                                // A stuck button (monster squeezed in a bag)
  while (BUTTON_PRESSED) {                       // must not drain the battery
    wdt_flag = false;
    button_flag = false;                         // Else sleep_now() returns at once
    sleep_now(WDT_SHORT);                        // Release wakes up at once by interrupt
    if (++n == (KEEP_ON * 1000UL) / 128) jq_off(); // Held too long: JQ8400 off
  }
  _delay_ms(20);                                 // Debounce
  wdt_flag = false;
  button_flag = false;
}

static void button(void) {
  _delay_ms(20);                                 // Debounce
  if (!BUTTON_PRESSED) return;
  PRR &= ~(1 << PRTIM0);                         // Timer 0 runs at 8MHz while the button
  TCCR0A = 0;                                    // is held: humans are perfectly random
  TCCR0B = (1 << CS00);

  if (music_box) {                               // Music box: next file
    play(box_file, false);
    box_file = (box_file >= files) ? 1 : box_file + 1;
  }
  else {
    uint16_t held = 0;                           // Measure how long the button is held
    while (BUTTON_PRESSED && (held < LONG_PRESS)) {
      _delay_ms(10);
      held += 10;
    }
    rng ^= ((uint32_t)TCNT0 << 16) ^ held;       // Mix in the exact pressing time
    if (rng == 0) rng = 1;                       // Xorshift must never be 0
    rnd();
    TCCR0B = 0;                                  // Timer 0 off, before anything can return
    PRR |= (1 << PRTIM0);
    if (held >= LONG_PRESS) {                    // Long press: go to sleep
      play(FILE_SLEEP, false);
      jq_off();
      asleep = true;
    }
    else {                                       // Tickled: laugh
      tickled = module_on ? tickled + 1 : 1;     // In a row = before the keep alive time ran out
      #if TICKLED_MAX > 0
        if (tickled >= TICKLED_MAX) {            // Too much: "Leave me alone!"
          play(FILE_ANNOYED, false);
          tickled = 0;
        }
        else
      #endif
      play(pick(BUTTON_FIRST, BUTTON_LAST), false);
      asleep = false;
      tired_ticks = TICKS(TIRED * 60UL);
      #if ANGRY_TALKS > 0
        angry = ANGRY_TALKS;                     // Tickled: now he is angry ...
        new_talk_time();                         // ... and insults sooner
      #endif
    }
  }
  TCCR0B = 0;                                    // Timer 0 off (music box path)
  PRR |= (1 << PRTIM0);
  wait_release();
}

//-------------------------------------------------------------------------------------------------
// Main

int main(void) {
  MCUSR = 0;
  wdt_disable();

  // Power saving
  ACSR  = (1 << ACD);                            // Analog comparator off
  PRR   = (1 << PRTIM0) | (1 << PRTIM1) | (1 << PRUSI) | (1 << PRADC); // Timers, USI, ADC off
  DIDR0 = (1 << AIN0D) | (1 << AIN1D) | (1 << ADC2D);  // No digital input on TX, RX, busy

  // Ports
  DDRB  = (1 << PIN_POWER);                      // Only the MOSFET gate is an output, low
  PORTB = (1 << PIN_BUTTON);                     // Button pull up

  // Button interrupt, always active
  GIMSK |= (1 << PCIE);
  PCMSK  = (1 << PCINT2);

  sei();

  // Start
  battery();                                     // First battery check without load
  jq_on();
  seed();                                        // New random seed while the JQ8400 is still busy
  #ifdef MUSIC_BOX
    files = 0;                                   // The answer can take a few seconds,
    for (uint8_t i = 0; (i < BOOT_POLLS) && (files == 0); i++) { // only here at power up
      files = jq_count();
      if (files == 0) _delay_ms(CMD_GAP);
    }
    music_box = (files > 0) && (files != FILES_TOTAL);
    if (files == 0) files = FILES_TOTAL;         // No answer at all: normal Cheapolino
  #endif
  #ifdef STARTUP_BEEP
    if (!music_box) play(FILE_BEEP, false);      // Stays on for KEEP_ON, first tickle comes soon
  #endif
  tired_ticks = TICKS(TIRED * 60UL);
  new_talk_time();
  asleep = music_box;                            // Music box only wakes by button

  // Main loop
  while (1) {
    if (button_flag || BUTTON_PRESSED) {         // Tickled
      button_flag = false;
      if (BUTTON_PRESSED && !empty) button();
    }

    if (wdt_flag) {                              // Every 8 seconds
      wdt_flag = false;
      if (module_on && (keep_ticks == 0 || --keep_ticks == 0)) jq_off();
      if (!asleep && !music_box && !empty) {
        if (--talk_ticks == 0) {                 // Time event: insult someone
          play(pick(TALK_FIRST, TALK_LAST), true);
          jq_off();                              // No keep alive after talking, saves 60% power
          new_talk_time();
        }
        if (--tired_ticks == 0) {                // Nobody tickled for a long time
          play(FILE_SLEEP, false);               // "Let me sleep"
          jq_off();
          asleep = true;
        }
      }
    }

    if (empty || (music_box && !module_on)) asleep = true;
    // Deep sleep without watchdog if nothing is to do, else wake every 8 seconds
    sleep_now((asleep && !module_on) ? WDT_OFF : WDT_LONG);
  }
}

ISR(WDT_vect) { wdt_flag = true; }               // Watchdog tick
ISR(PCINT0_vect) { button_flag = true; }         // Button
