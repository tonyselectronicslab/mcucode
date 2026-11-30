#include <Arduino.h>
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"

// NTSC Colour Subcarrier f_sc = 3.579545 MHz
// 4x f_sc pixel clock = 14.31818 MHz (910 ticks per 63.55 us scanline)
// System clock = 143.1818 MHz (10x pixel clock)
#define SYS_CLOCK_KHZ  143182
#define PIXEL_CLOCK_HZ 14318180.0f

#define H_TOTAL        910
// Align burst start to tick 76 (76 % 4 == 0)
#define H_SYNC         68    // 4.7 us sync tip
#define H_BP_PRE       8     // 0.56 us breezeway (68 + 8 = 76)
#define H_BURST        36    // 2.5 us (9 cycles of 4-step colorburst)
#define H_BP_POST      26    // 1.82 us back porch (total prefix = 138 ticks)

#define H_ACTIVE       748   // 52.2 us active video (187 color clocks)
#define H_FP           24    // 1.67 us front porch

#define V_TOTAL        262
#define V_SYNC_LINES   3
#define V_TOP_BLANK    16
#define V_ACTIVE       224

// 2-bit DAC voltage levels on GP0 (470R) + GP1 (220R):
// 0 = 0.00V (Sync), 1 = 0.30V (Black / Pedestal), 2 = 0.65V (Mid), 3 = 0.98V (Peak)
#define LVL_SYNC  0
#define LVL_BLACK 1
#define LVL_MID   2
#define LVL_HIGH  3

// 4-phase chroma patterns (each 4 ticks = 1 NTSC color cycle)
// Phase 0 = 0 deg, Phase 1 = 90 deg, Phase 2 = 180 deg, Phase 3 = 270 deg
const uint8_t COLOR_PHASES[7][4] = {
  {LVL_BLACK, LVL_BLACK, LVL_BLACK, LVL_BLACK}, // 0: Black
  {LVL_HIGH,  LVL_HIGH,  LVL_HIGH,  LVL_HIGH }, // 1: White
  {LVL_HIGH,  LVL_MID,   LVL_BLACK, LVL_MID  }, // 2: Yellow/Green
  {LVL_MID,   LVL_HIGH,  LVL_MID,   LVL_BLACK}, // 3: Red/Orange
  {LVL_BLACK, LVL_MID,   LVL_HIGH,  LVL_MID  }, // 4: Magenta/Blue
  {LVL_MID,   LVL_BLACK, LVL_MID,   LVL_HIGH }, // 5: Cyan
  {LVL_HIGH,  LVL_BLACK, LVL_HIGH,  LVL_BLACK}  // 6: Bright Neon
};

// Drawing canvas (187 chroma pixels wide x 224 tall)
#define CANVAS_W 187
#define CANVAS_H V_ACTIVE

#define NUM_POLYS 2
#define NUM_VERTS 4
#define TRAIL_LEN 8

typedef struct {
  int x[TRAIL_LEN][NUM_VERTS];
  int y[TRAIL_LEN][NUM_VERTS];
  int vx[NUM_VERTS];
  int vy[NUM_VERTS];
  uint8_t color_idx;
} Poly;

Poly polys[NUM_POLYS];

uint8_t fb[CANVAS_H][H_ACTIVE];
uint8_t hblank_line[H_TOTAL];
uint8_t vsync_line[H_TOTAL];
uint8_t active_prefix[H_SYNC + H_BP_PRE + H_BURST + H_BP_POST];
uint8_t active_suffix[H_FP];

PIO pio = pio0;
uint sm = 0;
int dma_chan;

const uint16_t comp_pio_ins[] = {
  0x6002 // out pins, 2
};
const struct pio_program comp_pio_prog = {
  .instructions = comp_pio_ins,
  .length = 1,
  .origin = -1
};

volatile uint32_t cur_line = 0;
volatile uint8_t sub_phase = 0;
volatile bool frame_ready = false;

void __not_in_flash_func(dma_comp_handler)() {
  dma_hw->ints0 = 1u << dma_chan;

  if (cur_line < V_SYNC_LINES) {
    dma_channel_set_read_addr(dma_chan, vsync_line, false);
    dma_channel_set_trans_count(dma_chan, H_TOTAL, true);
    cur_line++;
  } else if (cur_line < (V_SYNC_LINES + V_TOP_BLANK) || cur_line >= (V_SYNC_LINES + V_TOP_BLANK + V_ACTIVE)) {
    dma_channel_set_read_addr(dma_chan, hblank_line, false);
    dma_channel_set_trans_count(dma_chan, H_TOTAL, true);
    cur_line++;
    if (cur_line >= V_TOTAL) {
      cur_line = 0;
      frame_ready = true;
    }
  } else {
    uint32_t y = cur_line - (V_SYNC_LINES + V_TOP_BLANK);
    if (sub_phase == 0) {
      dma_channel_set_read_addr(dma_chan, active_prefix, false);
      dma_channel_set_trans_count(dma_chan, sizeof(active_prefix), true);
      sub_phase = 1;
    } else if (sub_phase == 1) {
      dma_channel_set_read_addr(dma_chan, fb[y], false);
      dma_channel_set_trans_count(dma_chan, H_ACTIVE, true);
      sub_phase = 2;
    } else {
      dma_channel_set_read_addr(dma_chan, active_suffix, false);
      dma_channel_set_trans_count(dma_chan, H_FP, true);
      sub_phase = 0;
      cur_line++;
    }
  }
}

void build_line_prefix(uint8_t *buf) {
  int idx = 0;
  // 1. Horizontal Sync (0V)
  for (int i = 0; i < H_SYNC; i++) buf[idx++] = LVL_SYNC;
  // 2. Breezeway (Black 0.3V)
  for (int i = 0; i < H_BP_PRE; i++) buf[idx++] = LVL_BLACK;
  // 3. NTSC Colorburst (9 cycles oscillating around Black level 1: 0, 1, 2, 1)
  // Note: idx starts at 75 (75 % 4 == 3), staying phase-locked to the 4-tick chroma grid!
  for (int i = 0; i < H_BURST; i++) {
    int phase = (idx) & 3;
    if (phase == 0) buf[idx++] = LVL_SYNC;
    else if (phase == 2) buf[idx++] = LVL_MID;
    else buf[idx++] = LVL_BLACK;
  }
  // 4. Post-burst Back Porch (Black 0.3V)
  for (int i = 0; i < H_BP_POST; i++) buf[idx++] = LVL_BLACK;
}

void setup_composite_color() {
  // Do NOT call set_sys_clock_khz() here; keep default 150 MHz clock so USB/RTOS don't hang

  memset(fb, LVL_BLACK, sizeof(fb));
  memset(active_suffix, LVL_BLACK, sizeof(active_suffix));

  build_line_prefix(active_prefix);
  build_line_prefix(hblank_line);
  memset(hblank_line + sizeof(active_prefix), LVL_BLACK, H_TOTAL - sizeof(active_prefix));

  memset(vsync_line, LVL_SYNC, H_TOTAL - H_SYNC);
  memset(vsync_line + (H_TOTAL - H_SYNC), LVL_BLACK, H_SYNC);

  uint offset = pio_add_program(pio, &comp_pio_prog);
  pio_gpio_init(pio, 0);
  pio_gpio_init(pio, 1);
  pio_sm_set_consecutive_pindirs(pio, sm, 0, 2, true);

  pio_sm_config c = pio_get_default_sm_config();
  sm_config_set_wrap(&c, offset, offset);
  sm_config_set_out_pins(&c, 0, 2);
  sm_config_set_out_shift(&c, true, true, 2);
  sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);

  // Fractional divider from default 150 MHz clock -> 14.31818 MHz (4x NTSC subcarrier)
  float div = (float)clock_get_hz(clk_sys) / PIXEL_CLOCK_HZ;
  sm_config_set_clkdiv(&c, 14.0f);

  pio_sm_init(pio, sm, offset, &c);
  pio_sm_set_enabled(pio, sm, true);

  dma_chan = dma_claim_unused_channel(true);
  dma_channel_config dc = dma_channel_get_default_config(dma_chan);
  channel_config_set_transfer_data_size(&dc, DMA_SIZE_8);
  channel_config_set_read_increment(&dc, true);
  channel_config_set_write_increment(&dc, false);
  channel_config_set_dreq(&dc, pio_get_dreq(pio, sm, true));

  dma_channel_configure(dma_chan, &dc, &pio->txf[sm], hblank_line, H_TOTAL, false);
  dma_channel_set_irq0_enabled(dma_chan, true);
  irq_set_exclusive_handler(DMA_IRQ_0, dma_comp_handler);
  irq_set_enabled(DMA_IRQ_0, true);
  dma_comp_handler();
}


// Writes 4 phase-locked sub-pixels for 1 full NTSC color cycle
inline void set_color_pixel(int x, int y, uint8_t color_idx) {
  if (x >= 0 && x < CANVAS_W && y >= 0 && y < CANVAS_H) {
    int base = x * 4;
    // Active region starts at tick 138 (138 % 4 == 2), align phase lookup to global line tick
    for (int i = 0; i < 4; i++) {
      int phase = (138 + base + i) & 3;
      fb[y][base + i] = COLOR_PHASES[color_idx][phase];
    }
  }
}

void draw_line(int x0, int y0, int x1, int y1, uint8_t color_idx) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy, e2;

  while (true) {
    set_color_pixel(x0, y0, color_idx);
    if (x0 == x1 && y0 == y1) break;
    e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

void draw_poly(int p_idx, int trail_idx, uint8_t color_idx) {
  for (int v = 0; v < NUM_VERTS; v++) {
    int next = (v + 1) % NUM_VERTS;
    draw_line(
      polys[p_idx].x[trail_idx][v],
      polys[p_idx].y[trail_idx][v],
      polys[p_idx].x[trail_idx][next],
      polys[p_idx].y[trail_idx][next],
      color_idx
    );
  }
}

void setup() {
  pinMode(LED_BUILTIN, OUTPUT);
  setup_composite_color();
  randomSeed(analogRead(26));

  for (int p = 0; p < NUM_POLYS; p++) {
    for (int v = 0; v < NUM_VERTS; v++) {
      int sx = random(15, CANVAS_W - 15);
      int sy = random(15, CANVAS_H - 15);
      for (int t = 0; t < TRAIL_LEN; t++) {
        polys[p].x[t][v] = sx;
        polys[p].y[t][v] = sy;
      }
      polys[p].vx[v] = (random(0, 2) ? 1 : -1) * random(1, 3);
      polys[p].vy[v] = (random(0, 2) ? 1 : -1) * random(1, 4);
    }
  }
  polys[0].color_idx = 5; // Cyan
  polys[1].color_idx = 4; // Magenta
}

void loop() {
  while (!frame_ready) { tight_loop_contents(); }
  frame_ready = false;

  static uint32_t frame_cnt = 0;
  frame_cnt++;

  // Heartbeat LED blink every 30 frames (0.5 sec)
  if (frame_cnt % 30 == 0) {
    digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));
  }

  for (int p = 0; p < NUM_POLYS; p++) {
    // Erase oldest trail to Black (index 0)
    draw_poly(p, TRAIL_LEN - 1, 0);

    // Shift trail history
    for (int t = TRAIL_LEN - 1; t > 0; t--) {
      for (int v = 0; v < NUM_VERTS; v++) {
        polys[p].x[t][v] = polys[p].x[t - 1][v];
        polys[p].y[t][v] = polys[p].y[t - 1][v];
      }
    }

    // Bounce leading vertices (trail index 0)
    for (int v = 0; v < NUM_VERTS; v++) {
      polys[p].x[0][v] += polys[p].vx[v];
      polys[p].y[0][v] += polys[p].vy[v];

      if (polys[p].x[0][v] <= 0 || polys[p].x[0][v] >= CANVAS_W - 1) {
        polys[p].vx[v] = -polys[p].vx[v];
        polys[p].x[0][v] = constrain(polys[p].x[0][v], 0, CANVAS_W - 1);
      }
      if (polys[p].y[0][v] <= 0 || polys[p].y[0][v] >= CANVAS_H - 1) {
        polys[p].vy[v] = -polys[p].vy[v];
        polys[p].y[0][v] = constrain(polys[p].y[0][v], 0, CANVAS_H - 1);
      }
    }

    // Cycle colors every 3 seconds (180 frames at 60Hz)
    if (frame_cnt % 180 == 0) {
      polys[p].color_idx = random(2, 7);
    }

    // Draw trailing lines in color and leading edge in bright white (index 1)
    for (int t = TRAIL_LEN - 1; t >= 0; t--) {
      uint8_t col = (t == 0) ? 1 : polys[p].color_idx;
      draw_poly(p, t, col);
    }
  }
}
