#include <SPI.h>
#include <GxEPD2_BW.h>
#include <Fonts/FreeMonoBold9pt7b.h>

static const int PIN_CLK  = 12;
static const int PIN_MOSI = 11;
static const int PIN_CS   = 10;
static const int PIN_DC   = 9;
static const int PIN_RST  = 8;
static const int PIN_BUSY = 13;

template <typename GxEPD2_Type>
void runDriverTest(const char* name) {
  Serial.printf("\n--- Testing driver: %s ---\n", name);

  GxEPD2_BW<GxEPD2_Type, GxEPD2_Type::HEIGHT> display(
    GxEPD2_Type(PIN_CS, PIN_DC, PIN_RST, PIN_BUSY)
  );

  display.epd2.selectSPI(SPI, SPISettings(2000000, MSBFIRST, SPI_MODE0));
  display.init(115200, true, 2, false);
  display.setRotation(1);

  int w = display.width();
  int h = display.height();

  display.setFullWindow();
  display.firstPage();
  do {
    display.fillRect(0, 0, w, h, GxEPD_WHITE);
    display.drawRect(2, 2, w - 4, h - 4, GxEPD_BLACK);
    display.drawRect(5, 5, w - 10, h - 10, GxEPD_BLACK);

    display.setFont(&FreeMonoBold9pt7b);
    display.setTextColor(GxEPD_BLACK);
    display.setCursor(12, 32);
    display.print("DRIVER TEST:");
    display.setCursor(12, 58);
    display.print(name);
    display.setCursor(12, 84);
    display.printf("%dx%d", w, h);
  } while (display.nextPage());

  display.hibernate();
  Serial.printf("Finished %s -> waiting 5s...\n", name);
  delay(5000);
}

void setup() {
  Serial.begin(115200);
  delay(500);

  SPI.begin(PIN_CLK, -1, PIN_MOSI, PIN_CS);

  runDriverTest<GxEPD2_213_BN>("GxEPD2_213_BN");
  runDriverTest<GxEPD2_213_B74>("GxEPD2_213_B74");
  runDriverTest<GxEPD2_213_B73>("GxEPD2_213_B73");
  runDriverTest<GxEPD2_213_GDEY0213B74>("GxEPD2_213_GDEY0213B74");

  Serial.println("\nAll tested 2.13 BW drivers completed.");
}

void loop() {}