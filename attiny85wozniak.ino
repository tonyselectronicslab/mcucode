#include <avr/io.h>
#include <avr/interrupt.h>

// 3-Bit DAC on PORTB:
// PB0 (Pin 5) = 1k ohm
// PB1 (Pin 6) = 470 ohm
// PB2 (Pin 7) = 2.2k ohm
#define SYNC_TIP   0x00  // 0.00V
#define BURST_LO   0x04  // 0.165V (PB2 only)
#define BLACK      0x01  // 0.348V (PB0 only)
#define BURST_HI   0x05  // 0.495V (PB0 + PB2)
#define WHITE      0x07  // 1.000V (All 3 pins)

#define NOP1() __asm__ __volatile__("nop\n\t")
#define NOP2() __asm__ __volatile__("rjmp .+0\n\t")

#define WAVE_CYCLE(hi, lo) \
    PORTB = (hi); NOP1();  \
    PORTB = (lo); NOP1();

// 28 cycles = 112 clocks exact
#define COLOR_BAR(hi, lo) do { \
    WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) \
    WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) \
    WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) \
    WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) \
    WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) \
    WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) \
    WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) WAVE_CYCLE(hi, lo) \
} while(0)

// Exact (count * 4) cycles including final fall-through
static inline void delay_4x(uint16_t count) {
    __asm__ __volatile__ (
        "1: sbiw %0, 1 \n\t"
        "brne 1b \n\t"
        "nop \n\t"
        : "+w" (count)
    );
}

int main(void) {
    cli();
    DDRB = 0x07;    // PB0, PB1, PB2 as outputs
    PORTB = BLACK;

    while (1) {
        // --- LINES 1 to 3: VSYNC (Exact 910 cycles/line) ---
        for (uint8_t line = 0; line < 3; line++) {
            PORTB = SYNC_TIP;       // 1
            delay_4x(205);          // 820
            PORTB = BLACK;          // 1
            delay_4x(21);           // 84
            NOP1();                 // 1 (+3 loop = 910)
        }

        // --- LINES 4 to 20: Top Blanking (Exact 910 cycles/line) ---
        for (uint8_t line = 0; line < 17; line++) {
            PORTB = SYNC_TIP;       // 1
            delay_4x(16);           // 64
            NOP2();                 // 2 [67]
            PORTB = BLACK;          // 1
            delay_4x(209);          // 836
            NOP2(); NOP1();         // 3 (+3 loop = 910)
        }

        // --- LINES 21 to 262: Active Video (Exact 910 cycles/line) ---
        for (uint8_t line = 0; line < 242; line++) {
            // 1. HSYNC: 67 cycles
            PORTB = SYNC_TIP;       // 1
            delay_4x(16);           // 64
            NOP2();                 // 2 [67]

            // 2. Breezeway: 9 cycles
            PORTB = BLACK;          // 1
            delay_4x(2);            // 8 [76]

            // 3. Symmetric Colorburst: 9 cycles (0.165V <-> 0.495V around 0.35V black)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO) // [112]

            // 4. Back Porch + Black Bar: 166 cycles
            PORTB = BLACK;          // 1
            delay_4x(41);           // 164
            NOP1();                 // 1 [278]

            // 5. Four Color Bars + 4x 1-clock phase shifts: 452 cycles
            COLOR_BAR(WHITE, BLACK);   // Green (0 deg)
            NOP1();                    // +90 deg
            COLOR_BAR(WHITE, BLACK);   // Blue (90 deg)
            NOP1();                    // +90 deg
            COLOR_BAR(WHITE, BLACK);   // Purple (180 deg)
            NOP1();                    // +90 deg
            COLOR_BAR(WHITE, BLACK);   // Orange (270 deg)
            NOP1();                    // +90 deg [730]

            // 6. White Bar: 140 cycles
            PORTB = WHITE;          // 1
            delay_4x(34);           // 136
            NOP2(); NOP1();         // 3 [870]

            // 7. Front Porch: 37 cycles (+3 loop = 40 -> 910 exact!)
            PORTB = BLACK;          // 1
            delay_4x(9);            // 36 [907 + 3 = 910]
        }
    }
}

