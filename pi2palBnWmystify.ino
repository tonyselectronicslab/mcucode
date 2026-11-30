#include <Arduino.h>
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"

// Uncomment ONE standard below (PAL is standard in the UK, both work on LG TVs)
#define USE_PAL
// #define USE_NTSC

#ifdef USE_PAL
  // PAL 50Hz: 64.0 us per scanline, 312 lines per field (288p progressive)
  // 10 MHz pixel clock = 640 ticks/line
  #define PIXEL_CLOCK_HZ 10000000.0f
  #define H_TOTAL        640
  #define H_SYNC         47
  #define H_BP           57
  #define H_ACTIVE       512
  #define H_FP           24
  #define V_TOTAL        312
  #define V_SYNC_LINES   3
  #define V_TOP_BLANK    36
  #define V_ACTIVE       240
#else
  // NTSC 60Hz: 63.55 us per scanline, 262 lines per field (240p progressive)
  // 10 MHz pixel clock = 636 ticks/line
  #define PIXEL_CLOCK_HZ 10000000.0f
  #define H_TOTAL        636
  #define H_SYNC         47
  #define H_BP           47
  #define H_ACTIVE       512
  #define H_FP           30
  #define V_TOTAL        262
  #define V_SYNC_LINES   3
  #define V_TOP_BLANK    16
  #define V_ACTIVE       224
#endif

// 2-bit voltage levels on GP0 (470R) + GP1 (220R):
// 0 = 0.00V (Sync tip)
// 1 = 0.30V (True Black / Blanking)
// 2 = 0.65V (Grey trail)
// 3 = 0.98V (Bright White)
#define LVL_SYNC  0
#define LVL_BLACK 1
#define LVL_GREY  2
#define LVL_WHITE 3

#define CANVAS_W 256
#define CANVAS_H V_ACTIVE

#define NUM_POLYS 2
#define NUM_VERTS 4
#define TRAIL_LEN 8

typedef struct {
  int x[TRAIL_LEN][NUM_VERTS];
  int y[TRAIL_LEN][NUM_VERTS];
  int vx[NUM_VERTS];
  int vy[NUM_VERTS];
} Poly;

Poly polys[NUM_POLYS];

uint8_t fb[CANVAS_H][H_ACTIVE];
uint8_t sync_pulse_buf[H_SYNC];
uint8_t black_porch_buf[H_BP + H_FP];
uint8_t vsync_line_buf[H_TOTAL];
uint8_t vblank_line_buf[H_TOTAL];

PIO pio = pio0;
uint sm = 0;
int dma_chan;

// PIO shifts 2 bits (GP0 and GP1) per pixel clock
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
    dma_channel_set_read_addr(dma_chan, vsync_line_buf, false);
    dma_channel_set_trans_count(dma_chan, H_TOTAL, true);
    cur_line++;
  } else if (cur_line < (V_SYNC_LINES + V_TOP_BLANK) || cur_line >= (V_SYNC_LINES + V_TOP_BLANK + V_ACTIVE)) {
    dma_channel_set_read_addr(dma_chan, vblank_line_buf, false);
    dma_channel_set_trans_count(dma_chan, H_TOTAL, true);
    cur_line++;
    if (cur_line >= V_TOTAL) {
      cur_line = 0;
      frame_ready = true;
    }
  } else {
    uint32_t y = cur_line - (V_SYNC_LINES + V_TOP_BLANK);
    if (sub_phase == 0) {
      dma_channel_set_read_addr(dma_chan, sync_pulse_buf, false);
      dma_channel_set_trans_count(dma_chan, H_SYNC, true);
      sub_phase = 1;
    } else if (sub_phase == 1) {
      dma_channel_set_read_addr(dma_chan, black_porch_buf, false);
      dma_channel_set_trans_count(dma_chan, H_BP, true);
      sub_phase = 2;
    } else if (sub_phase == 2) {
      dma_channel_set_read_addr(dma_chan, fb[y], false);
      dma_channel_set_trans_count(dma_chan, H_ACTIVE, true);
      sub_phase = 3;
    } else {
      dma_channel_set_read_addr(dma_chan, black_porch_buf, false);
      dma_channel_set_trans_count(dma_chan, H_FP, true);
      sub_phase = 0;
      cur_line++;
    }
  }
}

void setup_composite() {
  memset(fb, LVL_BLACK, sizeof(fb));
  memset(sync_pulse_buf, LVL_SYNC, sizeof(sync_pulse_buf));
  memset(black_porch_buf, LVL_BLACK, sizeof(black_porch_buf));

  // Normal blanking line: starts with low H-Sync (0V), followed by True Black (0.3V)
  memset(vblank_line_buf, LVL_SYNC, H_SYNC);
  memset(vblank_line_buf + H_SYNC, LVL_BLACK, H_TOTAL - H_SYNC);

  // VSync line: broad low sync pulse (0V), followed by brief high equalization pulse (0.3V)
  memset(vsync_line_buf, LVL_SYNC, H_TOTAL - H_SYNC);
  memset(vsync_line_buf + (H_TOTAL - H_SYNC), LVL_BLACK, H_SYNC);

  uint offset = pio_add_program(pio, &comp_pio_prog);
  pio_gpio_init(pio, 0); // GP0
  pio_gpio_init(pio, 1); // GP1
  pio_sm_set_consecutive_pindirs(pio, sm, 0, 2, true);

  pio_sm_config c = pio_get_default_sm_config();
  sm_config_set_wrap(&c, offset, offset);
  sm_config_set_out_pins(&c, 0, 2);
  sm_config_set_out_shift(&c, true, true, 2); // Auto-pull after 2 bits (1 byte per DMA transfer)
  sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);

  float div = (float)clock_get_hz(clk_sys) / PIXEL_CLOCK_HZ;
  sm_config_set_clkdiv(&c, div);

  pio_sm_init(pio, sm, offset, &c);
  pio_sm_set_enabled(pio, sm, true);

  dma_chan = dma_claim_unused_channel(true);
  dma_channel_config dc = dma_channel_get_default_config(dma_chan);
  channel_config_set_transfer_data_size(&dc, DMA_SIZE_8);
  channel_config_set_read_increment(&dc, true);
  channel_config_set_write_increment(&dc, false);
  channel_config_set_dreq(&dc, pio_get_dreq(pio, sm, true));

  dma_channel_configure(dma_chan, &dc, &pio->txf[sm], vblank_line_buf, H_TOTAL, false);
  dma_channel_set_irq0_enabled(dma_chan, true);
  irq_set_exclusive_handler(DMA_IRQ_0, dma_comp_handler);
  irq_set_enabled(DMA_IRQ_0, true);
  dma_comp_handler();
}

inline void set_pixel(int x, int y, uint8_t val) {
  if (x >= 0 && x < CANVAS_W && y >= 0 && y < CANVAS_H) {
    fb[y][x * 2] = val;
    fb[y][x * 2 + 1] = val;
  }
}

void draw_line(int x0, int y0, int x1, int y1, uint8_t val) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy, e2;

  while (true) {
    set_pixel(x0, y0, val);
    if (x0 == x1 && y0 == y1) break;
    e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

void draw_poly(int p_idx, int trail_idx, uint8_t val) {
  for (int v = 0; v < NUM_VERTS; v++) {
    int next = (v + 1) % NUM_VERTS;
    draw_line(
      polys[p_idx].x[trail_idx][v],
      polys[p_idx].y[trail_idx][v],
      polys[p_idx].x[trail_idx][next],
      polys[p_idx].y[trail_idx][next],
      val
    );
  }
}

void setup() {
  setup_composite();
  randomSeed(analogRead(26));

  pinMode(LED_BUILTIN, OUTPUT);

  for (int p = 0; p < NUM_POLYS; p++) {
    for (int v = 0; v < NUM_VERTS; v++) {
      int sx = random(20, CANVAS_W - 20);
      int sy = random(20, CANVAS_H - 20);
      for (int t = 0; t < TRAIL_LEN; t++) {
        polys[p].x[t][v] = sx;
        polys[p].y[t][v] = sy;
      }
      polys[p].vx[v] = (random(0, 2) ? 1 : -1) * random(1, 4);
      polys[p].vy[v] = (random(0, 2) ? 1 : -1) * random(1, 4);
    }
  }
}

void loop() {
  while (!frame_ready) { tight_loop_contents(); }
  frame_ready = false;

  static uint8_t led_cnt = 0;
if (++led_cnt >= 25) { // Blinks once per second at 50Hz PAL
  led_cnt = 0;
  digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));
}

  for (int p = 0; p < NUM_POLYS; p++) {
    // Erase oldest trail to True Black (1)
    draw_poly(p, TRAIL_LEN - 1, LVL_BLACK);

    // Shift trail history
    for (int t = TRAIL_LEN - 1; t > 0; t--) {
      for (int v = 0; v < NUM_VERTS; v++) {
        polys[p].x[t][v] = polys[p].x[t - 1][v];
        polys[p].y[t][v] = polys[p].y[t - 1][v];
      }
    }

        // Move & bounce leading polygon (trail index 0)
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

    // Draw trailing lines in Grey (2) and leading head in White (3)
    for (int t = TRAIL_LEN - 1; t >= 0; t--) {
      uint8_t shade = (t < 3) ? LVL_WHITE : LVL_GREY;
      draw_poly(p, t, shade);
    }
  }
}
