/*
  Project : ATtiny45 – Custom IR Projector Remote (Casio / NEC protocol)
  Author  : Mert Konyar
  Clock   : 8 MHz internal oscillator (burn the "8 MHz internal" fuses first!)
  Toolchain: Arduino IDE + ATTinyCore, or plain avr-gcc (see README)

  PIN MAPPING (physical pins)
    Pin 5 (PB0 / OC0A) : IR LED drive (via NPN transistor)
    Pin 7 (PB2)        : POWER button
    Pin 6 (PB1)        : INPUT button
    Pin 2 (PB3)        : DOWN  button
    Pin 3 (PB4)        : UP    button

  HOW IT WORKS
    * 38 kHz carrier : Timer0 in CTC mode toggles OC0A (PB0) in hardware.
                       f = F_CPU / (2 * (OCR0A + 1)) = 8 MHz / (2 * 106) = 37.7 kHz.
                       A "mark" simply connects OC0A to the pin, a "space" disconnects it,
                       so carrier timing no longer depends on CPU instruction overhead.
    * Power saving   : When no button is pressed the MCU enters SLEEP_MODE_PWR_DOWN
                       (~0.1 uA typ.). Any button press raises a pin-change interrupt
                       (PCINT1..4) which wakes the CPU. The ADC and unused peripherals are
                       switched off, giving years of standby on a CR2032.
    * Framing        : NEC style – 9 ms leader, 4.5 ms space, 4 bytes LSB first
                       (address, address 2, command, ~command), 560 us stop mark.

  NOTE: This sketch does not use millis()/delay() from the Arduino core because Timer0 is
  re-purposed for the carrier. All delays use avr-libc's _delay_us/_delay_ms.
*/

#ifndef F_CPU
#define F_CPU 8000000UL
#endif

#include <avr/io.h>
#include <avr/interrupt.h>
#include <avr/sleep.h>
#include <avr/power.h>
#include <util/delay.h>

// ---------------- pins ----------------
#define IR_BIT     PB0
#define BTN_POWER  PB2
#define BTN_INPUT  PB1
#define BTN_DOWN   PB3
#define BTN_UP     PB4
#define BTN_MASK   (_BV(BTN_POWER) | _BV(BTN_INPUT) | _BV(BTN_DOWN) | _BV(BTN_UP))

// ---------------- Casio projector codes (NEC) ----------------
#define ADDR1      0x84
#define ADDR2      0xF4
#define CMD_POWER  0x0B
#define CMD_INPUT  0x0A
#define CMD_DOWN   0x4B
#define CMD_UP     0x4A

#define CARRIER_OCR 105   // 8 MHz / (2 * 106) = 37.7 kHz

// Forward declarations (keeps the file valid outside the Arduino IDE)
static void carrierInit(void);
static void mark(uint16_t us);
static void space(uint16_t us);
static void sendByte(uint8_t data);
static void sendNecPacket(uint8_t a1, uint8_t a2, uint8_t cmd);
static void goToSleep(void);
static uint8_t readButtons(void);

// Wake-up only; the main loop decides what to send.
ISR(PCINT0_vect) {}

static void carrierInit(void) {
  DDRB  |= _BV(IR_BIT);          // PB0 output
  PORTB &= ~_BV(IR_BIT);         // LED off
  TCCR0A = _BV(WGM01);           // CTC, OC0A disconnected for now
  TCCR0B = _BV(CS00);            // clk/1
  OCR0A  = CARRIER_OCR;
}

// Carrier ON for 'us' microseconds (hardware toggles PB0 at 2 x 38 kHz).
static void mark(uint16_t us) {
  TCNT0 = 0;
  TCCR0A |= _BV(COM0A0);         // connect OC0A: toggle on compare match
  while (us >= 10) { _delay_us(10); us -= 10; }
  TCCR0A &= ~_BV(COM0A0);        // disconnect
  PORTB  &= ~_BV(IR_BIT);        // make sure the LED ends up off
}

// Carrier OFF for 'us' microseconds.
static void space(uint16_t us) {
  PORTB &= ~_BV(IR_BIT);
  while (us >= 10) { _delay_us(10); us -= 10; }
}

// NEC: logic 1 = 560 us mark + 1690 us space, logic 0 = 560 us mark + 560 us space, LSB first.
static void sendByte(uint8_t data) {
  for (uint8_t i = 0; i < 8; i++) {
    mark(560);
    space((data & 0x01) ? 1690 : 560);
    data >>= 1;
  }
}

static void sendNecPacket(uint8_t a1, uint8_t a2, uint8_t cmd) {
  mark(9000); space(4500);       // leader (receiver AGC settles here)
  sendByte(a1);
  sendByte(a2);
  sendByte(cmd);
  sendByte((uint8_t)~cmd);       // inverted command = integrity check
  mark(560);                     // stop mark
}

static uint8_t readButtons(void) {
  return (uint8_t)(~PINB) & BTN_MASK;   // active-low (internal pull-ups)
}

static void goToSleep(void) {
  GIFR  |= _BV(PCIF);            // clear a stale pin-change flag
  GIMSK |= _BV(PCIE);            // enable pin-change interrupts
  set_sleep_mode(SLEEP_MODE_PWR_DOWN);
  cli();
  if (!readButtons()) {          // only sleep if nothing is held down
    sleep_enable();
    sei();
    sleep_cpu();                 // ... zzz ... woken by PCINT
    sleep_disable();
  }
  sei();
  GIMSK &= ~_BV(PCIE);
}

void setup() {
  // Buttons: inputs with internal pull-ups (no external resistors on the PCB)
  DDRB  &= ~BTN_MASK;
  PORTB |=  BTN_MASK;
  PCMSK  =  BTN_MASK;            // PCINT1..4 can wake the MCU

  // Power reduction: ADC + analog comparator off, Timer1 and USI unused
  ADCSRA &= ~_BV(ADEN);
  ACSR   |=  _BV(ACD);
  power_adc_disable();
  power_timer1_disable();
  power_usi_disable();

  carrierInit();
  sei();
}

void loop() {
  goToSleep();
  _delay_ms(30);                 // debounce after wake-up

  uint8_t pressed = readButtons();
  uint8_t cmd;
  if      (pressed & _BV(BTN_POWER)) cmd = CMD_POWER;
  else if (pressed & _BV(BTN_INPUT)) cmd = CMD_INPUT;
  else if (pressed & _BV(BTN_DOWN))  cmd = CMD_DOWN;
  else if (pressed & _BV(BTN_UP))    cmd = CMD_UP;
  else return;                   // bounce / glitch -> back to sleep

  // Send 3 frames so the projector catches it even from standby or with IR noise
  for (uint8_t i = 0; i < 3; i++) {
    sendNecPacket(ADDR1, ADDR2, cmd);
    _delay_ms(40);
  }

  while (readButtons()) {}       // wait for release -> no auto-repeat
  _delay_ms(150);
}

#ifndef ARDUINO
// Plain avr-gcc build: provide main() ourselves.
int main(void) {
  setup();
  for (;;) loop();
}
#endif
