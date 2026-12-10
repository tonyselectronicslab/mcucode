#include <avr/io.h>
#include <avr/interrupt.h>

// 4-bit PORTB DAC levels (Pins 14, 15, 16, 17 -> PB0..PB3)
#define SYNC   0   // 0.00V
#define BLANK  4   // 0.31V (Black)

// Full-strength Color Burst (1 to 7 centered around 4)
#define BURST_0 4
#define BURST_1 1
#define BURST_2 4
#define BURST_3 7

// Emit 10 waves (40 CPU cycles = 2.8 us) using 4 distinct immediate values
#define EMIT_BOX_10(v0, v1, v2, v3) \
  asm volatile( \
    "ldi r16, %[c0]\n\t" \
    "ldi r17, %[c1]\n\t" \
    "ldi r18, %[c2]\n\t" \
    "ldi r19, %[c3]\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    "out %[port], r16\n\t" "out %[port], r17\n\t" "out %[port], r18\n\t" "out %[port], r19\n\t" \
    : : [port] "I" (_SFR_IO_ADDR(PORTB)), \
        [c0] "M" (v0), [c1] "M" (v1), [c2] "M" (v2), [c3] "M" (v3) \
    : "r16", "r17", "r18", "r19" \
  )

volatile uint16_t scanline = 0;
volatile uint8_t frame_count = 0;

void setup() {
  // Pins 14, 15, 16, 17 (PB0..PB3) = 4-bit video DAC
  DDRB |= (1 << PB0) | (1 << PB1) | (1 << PB2) | (1 << PB3);
  PORTB = BLANK;

  // Pin 2 (PD0) = 500ms Heartbeat LED
  DDRD |= (1 << PD0);
  PORTD &= ~(1 << PD0);

  // Disable Timer0 (millis) to eliminate jitter
  TIMSK0 = 0;

  // Timer1 CTC mode: 910 cycles @ 14.31818 MHz = 63.555 us NTSC line
  cli();
  TCCR1A = 0;
  TCCR1B = (1 << WGM12) | (1 << CS10);
  OCR1A = 909;
  TIMSK1 = (1 << OCIE1A);
  sei();
}

ISR(TIMER1_COMPA_vect) {
  uint16_t line = scanline;

  // --- VERTICAL SYNC & BLANKING (Lines 0 to 21) ---
  if (line < 3) {
    PORTB = SYNC;
    __builtin_avr_delay_cycles(800);
    PORTB = BLANK;
  } 
  else if (line < 22) {
    PORTB = SYNC;
    __builtin_avr_delay_cycles(67);
    PORTB = BLANK;
  } 
  // --- VISIBLE ACTIVE VIDEO (Lines 22 to 261) ---
  else {
    // 1. Horizontal Sync (4.7 us = 67 cycles)
    PORTB = SYNC;
    __builtin_avr_delay_cycles(67);

    // 2. Breezeway (0.6 us = 9 cycles)
    PORTB = BLANK;
    __builtin_avr_delay_cycles(9);

    // 3. Color Burst: 10 cycles of 3.579545 MHz subcarrier
    EMIT_BOX_10(BURST_0, BURST_1, BURST_2, BURST_3);

    // 4. Back Porch (2.2 us = ~32 cycles)
    PORTB = BLANK;
    __builtin_avr_delay_cycles(32);

    // 5. Draw 6 Colored Boxes per row
    if (line >= 45 && line < 105) {
      // TOP ROW: 6 Clean Vertical Colored Boxes
      EMIT_BOX_10(15, 15, 15, 15); // White
      EMIT_BOX_10(15, 15,  8,  8); // Yellow
      EMIT_BOX_10( 8, 15, 15,  8); // Cyan
      EMIT_BOX_10( 6,  9, 15, 12); // Green
      EMIT_BOX_10(15,  9,  6, 12); // Magenta
      EMIT_BOX_10(15,  9,  4,  9); // Red
    } 
    else if (line >= 115 && line < 175) {
      // MIDDLE ROW: Different Colors
      EMIT_BOX_10( 9,  4,  9, 15); // Blue
      EMIT_BOX_10(15, 12,  8, 12); // Pink
      EMIT_BOX_10(11, 15, 11,  8); // Lime
      EMIT_BOX_10( 8, 12, 15, 12); // Sky Blue
      EMIT_BOX_10(15, 11,  5,  9); // Orange
      EMIT_BOX_10(12,  6,  9, 15); // Violet
    } 
    else if (line >= 185 && line < 240) {
      // BOTTOM ROW: Red / Green / Blue / Yellow / Cyan / Magenta
      EMIT_BOX_10(15,  9,  4,  9); // Red
      EMIT_BOX_10( 6,  9, 15, 12); // Green
      EMIT_BOX_10( 9,  4,  9, 15); // Blue
      EMIT_BOX_10(15, 15,  8,  8); // Yellow
      EMIT_BOX_10( 8, 15, 15,  8); // Cyan
      EMIT_BOX_10(15,  9,  6, 12); // Magenta
    }

    // 6. Front Porch
    PORTB = BLANK;
  }

  line++;
  if (line >= 262) {
    line = 0;
    frame_count++;
    if (frame_count >= 30) {
      frame_count = 0;
      PIND = (1 << PD0); // Toggle Pin 2 LED every 500ms
    }
  }
  scanline = line;
}

void loop() {
  while (1) {}
}
