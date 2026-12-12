#include <avr/io.h>
#include <avr/interrupt.h>

#define SYNC_TIP   0x00  // 0.00V
#define BURST_LO   0x04  // 0.165V
#define BLACK      0x01  // 0.348V
#define BURST_HI   0x05  // 0.495V
#define WHITE      0x07  // 1.000V

#define NOP1() __asm__ __volatile__("nop\n\t")
#define NOP2() __asm__ __volatile__("rjmp .+0\n\t")

#define WAVE_CYCLE(hi, lo) \
    PORTB = (hi); NOP1();  \
    PORTB = (lo); NOP1();

// Helper macro for 4 raw 'out' instructions inside a single asm block
#define OUT4(p1, p2, p3, p4) \
    "out %0, " p1 "\n\t" \
    "out %0, " p2 "\n\t" \
    "out %0, " p3 "\n\t" \
    "out %0, " p4 "\n\t"

// Outputs 11 repetitions (44 clocks) using %1 (lo) and %2 (hi)
// Zero global register variables needed—100% Arduino IDE compatible!
#define BAR15(p1, p2, p3, p4) __asm__ __volatile__ ( \
    OUT4(p1,p2,p3,p4) OUT4(p1,p2,p3,p4) OUT4(p1,p2,p3,p4) OUT4(p1,p2,p3,p4) \
    OUT4(p1,p2,p3,p4) OUT4(p1,p2,p3,p4) OUT4(p1,p2,p3,p4) OUT4(p1,p2,p3,p4) \
    OUT4(p1,p2,p3,p4) OUT4(p1,p2,p3,p4) OUT4(p1,p2,p3,p4) \
    : : "I" (_SFR_IO_ADDR(PORTB)), "r" ((uint8_t)BLACK), "r" ((uint8_t)WHITE) \
)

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
    DDRB = 0x07;
    PORTB = BLACK;

    while (1) {
        // --- LINES 1 to 3: VSYNC ---
        for (uint8_t line = 0; line < 3; line++) {
            PORTB = SYNC_TIP;
            delay_4x(205);
            PORTB = BLACK;
            delay_4x(21);
            NOP2();
        }

        // --- LINES 4 to 20: Top Blanking ---
        for (uint8_t line = 0; line < 17; line++) {
            PORTB = SYNC_TIP;
            delay_4x(16);
            NOP2();
            PORTB = BLACK;
            delay_4x(209);
            NOP2(); NOP2();
        }

        // --- LINES 21 to 262: Active Video ---
        for (uint8_t line = 0; line < 242; line++) {
            // 1. HSYNC: 67 cycles
            PORTB = SYNC_TIP;
            delay_4x(16);
            NOP2();

            // 2. Breezeway: 9 cycles
            PORTB = BLACK;
            delay_4x(2);

            // 3. Symmetric Colorburst: 36 cycles (Identical to working 6-color sketch)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)
            WAVE_CYCLE(BURST_HI, BURST_LO)

            // 4. Back Porch: 68 cycles
            PORTB = BLACK;
            delay_4x(16);
            NOP2(); NOP1();

            // 5. All 15 Apple II Lo-Res Colors (%1 = BLACK, %2 = WHITE)
            BAR15("%1", "%1", "%1", "%1");  // 1. Black (0000)

            BAR15("%2", "%1", "%1", "%1");  // 2. Dark Green   (1000)
            BAR15("%1", "%2", "%1", "%1");  // 3. Dark Blue    (0100)
            BAR15("%1", "%1", "%2", "%1");  // 4. Magenta      (0010)
            BAR15("%1", "%1", "%1", "%2");  // 5. Brown        (0001)

            BAR15("%2", "%2", "%1", "%1");  // 6. Bright Green (1100)
            BAR15("%1", "%2", "%2", "%1");  // 7. Medium Blue  (0110)
            BAR15("%1", "%1", "%2", "%2");  // 8. Purple       (0011)
            BAR15("%2", "%1", "%1", "%2");  // 9. Orange       (1001)

            BAR15("%2", "%2", "%2", "%1");  // 10. Light Green (1110)
            BAR15("%1", "%2", "%2", "%2");  // 11. Aqua        (0111)
            BAR15("%2", "%1", "%2", "%2");  // 12. Pink        (1011)
            BAR15("%2", "%2", "%1", "%2");  // 13. Yellow      (1101)

            BAR15("%2", "%1", "%2", "%1");  // 14. Gray        (1010 - 7.16 MHz)
            BAR15("%2", "%2", "%2", "%2");  // 15. White       (1111)

            // 6. Front Porch (Exact match to working 6-color timing)
            PORTB = BLACK;
            delay_4x(16);
            NOP2(); NOP1();
        }
    }
}
