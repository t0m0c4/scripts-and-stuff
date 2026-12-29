#include <SPI.h>
#include <GxEPD2_BW.h>
#include <Fonts/FreeMonoBold18pt7b.h>
#include <Fonts/FreeMonoBold9pt7b.h>

static const int PIN_CLK  = 12;
static const int PIN_MOSI = 11;
static const int PIN_CS   = 10;
static const int PIN_DC   = 9;
static const int PIN_RST  = 8;
static const int PIN_BUSY = 13;

static const int START_VAL = 0;
static const int END_VAL   = 0;

GxEPD2_BW<GxEPD2_154_GDEY0154D67, GxEPD2_154_GDEY0154D67::HEIGHT> display(
  GxEPD2_154_GDEY0154D67(PIN_CS, PIN_DC, PIN_RST, PIN_BUSY)
);

void showValue(const char* modeLabel, int value) {
  Serial.printf("%s: %d\n", modeLabel, value);

  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    display.setTextColor(GxEPD_BLACK);

    display.setFont(&FreeMonoBold9pt7b);
    display.setCursor(12, 30);
    display.print(modeLabel);

    display.setFont(&FreeMonoBold18pt7b);
    display.setCursor(12, 85);
    display.print(value);
  } while (display.nextPage());
}

void setup() {
  Serial.begin(115200);
  delay(500);

  SPI.begin(PIN_CLK, -1, PIN_MOSI, PIN_CS);
  display.epd2.selectSPI(SPI, SPISettings(4000000, MSBFIRST, SPI_MODE0));
  display.init(115200, true, 2, false);
  display.setRotation(1);
}

void loop() {
  // Count up from START_VAL to 10
  for (int i = START_VAL; i <= 10; i++) {
    showValue("UP TO 10", i);
  }

  // Count down from 10 to END_VAL
  for (int i = 10; i >= END_VAL; i--) {
    showValue("DOWN", i);
  }

  // Sleep/pause for 1 second before repeating
  Serial.println("Sleeping 1s...");
  delay(1000);
}