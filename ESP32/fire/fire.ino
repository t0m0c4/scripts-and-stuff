#include <TFT_eSPI.h>

TFT_eSPI tft = TFT_eSPI();

// 160x120 scaled 2x -> 320x240 landscape for high FPS and chunky retro pixels
static const int FIRE_W = 160;
static const int FIRE_H = 120;
static const int SCALE  = 2;

static uint8_t  fireGrid[FIRE_W * FIRE_H];
static uint16_t palette[256];
static uint16_t lineBuf[FIRE_W * SCALE];

// Fast xorshift32 PRNG (avoids slow per-pixel random() overhead)
static uint32_t rngState = 0x5A17C39Du;
static inline uint32_t fastRand() {
  uint32_t x = rngState;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  rngState = x;
  return x;
}

// Build a smooth deep-blue -> cobalt -> electric cyan-blue -> bright ice-white palette
void buildBlueFirePalette() {
  for (int i = 0; i < 256; i++) {
    uint8_t r = 0, g = 0, b = 0;

    if (i < 64) {
      // 0..63: Black -> deep royal blue
      r = 0;
      g = (uint8_t)((i * 24) / 63);
      b = (uint8_t)((i * 190) / 63);
    } else if (i < 140) {
      // 64..139: Deep royal blue -> vivid electric blue
      int t = i - 64;
      r = (uint8_t)((t * 20) / 75);
      g = (uint8_t)(24 + (t * 116) / 75);
      b = (uint8_t)(190 + (t * 65) / 75);
    } else if (i < 210) {
      // 140..209: Electric blue -> bright cyan-blue flame core
      int t = i - 140;
      r = (uint8_t)(20 + (t * 95) / 69);
      g = (uint8_t)(140 + (t * 95) / 69);
      b = 255;
    } else {
      // 210..255: Bright cyan-blue -> hot pale blue-white tips
      int t = i - 110;
      r = (uint8_t)(115 + (t * 140) / 45);
      g = (uint8_t)(235 + (t * 20) / 45);
      b = 255;
    }

    palette[i] = tft.color565(r, g, b);
  }
}

// Seed hot blue-white embers along the bottom scanline
void seedBottomRow() {
  int lastRow = (FIRE_H - 1) * FIRE_W;
  for (int x = 0; x < FIRE_W; x++) {
    uint32_t rnd = fastRand();
    fireGrid[lastRow + x] = ((rnd & 0xFF) < 190) ? 255 : (uint8_t)((rnd >> 8) & 0x2F);
  }
}

void updateFire() {
  seedBottomRow();

  for (int x = 0; x < FIRE_W; x++) {
    fireGrid[x] = 0;
  }

  for (int y = 1; y < FIRE_H - 1; y++) {
    int dstRow = (y - 1) * FIRE_W;
    int srcRow = y * FIRE_W;
    int dnRow  = (y + 1) * FIRE_W;

    uint32_t rnd = fastRand();

    for (int x = 0; x < FIRE_W; x++) {
      if ((x & 3) == 0) {
        rnd = fastRand();
      }

      int left  = (x > 0) ? x - 1 : x;
      int right = (x < FIRE_W - 1) ? x + 1 : x;

      int avg = ((int)fireGrid[srcRow + left] +
                 (int)fireGrid[srcRow + x] +
                 (int)fireGrid[srcRow + right] +
                 (int)fireGrid[dnRow + x] +
                 (int)fireGrid[dnRow + x]) / 5;

      int cool = (int)((rnd >> ((x & 3) * 2)) & 0x01); // 0 or 1 cooling per step
      int val = avg - cool;
      fireGrid[dstRow + x] = (val > 0) ? (uint8_t)val : 0;
    }
  }
}

// Push scaled scanlines in a single SPI transaction
void renderFire() {
  tft.startWrite();
  for (int y = 0; y < FIRE_H; y++) {
    int row = y * FIRE_W;
    for (int x = 0; x < FIRE_W; x++) {
      uint16_t col = palette[fireGrid[row + x]];
      int idx = x * SCALE;
      lineBuf[idx]     = col;
      lineBuf[idx + 1] = col;
    }

    int screenY = y * SCALE;
    tft.pushImage(0, screenY,     FIRE_W * SCALE, 1, lineBuf);
    tft.pushImage(0, screenY + 1, FIRE_W * SCALE, 1, lineBuf);
  }
  tft.endWrite();
}

void setup() {
  pinMode(21, OUTPUT);
  digitalWrite(21, HIGH); // Backlight on

  rngState ^= (uint32_t)analogRead(0) * 2654435761u;
  buildBlueFirePalette();
  memset(fireGrid, 0, sizeof(fireGrid));

  tft.init();
  tft.setRotation(1);     // 320x240 landscape
  tft.setSwapBytes(true); // Proper RGB565 byte order for pushImage
  tft.fillScreen(TFT_BLACK);
}

void loop() {
  updateFire();
  renderFire();
}