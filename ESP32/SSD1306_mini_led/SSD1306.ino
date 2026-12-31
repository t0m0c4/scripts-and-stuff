#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#define SCREEN_WIDTH 128 // OLED display width, in pixels
#define SCREEN_HEIGHT 64 // OLED display height, in pixels

#define OLED_RESET    -1 // Reset pin (-1 since your display has 4 pins)
#define SCREEN_ADDRESS 0x3C

// ESP32-S3 default I2C pins
#define SDA_PIN 8
#define SCL_PIN 9

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

void setup() {
  Serial.begin(115200);

  // Initialize I2C on ESP32-S3 pins
  Wire.begin(SDA_PIN, SCL_PIN);

  // Initialize the OLED display
  if (!display.begin(SSD1306_SWITCHCAPVCC, SCREEN_ADDRESS)) {
    Serial.println(F("SSD1306 allocation failed. Check wiring or I2C address!"));
    for (;;); // Stop here if display isn't found
  }

  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println(F("ESP32-S3 OLED Test"));
  display.drawLine(0, 12, 127, 12, SSD1306_WHITE);
  display.setCursor(0, 20);
  display.println(F("Status: Connected!"));
  display.display();
}

void loop() {
  // Update a simple uptime counter every second
  display.fillRect(0, 40, 128, 20, SSD1306_BLACK); // Clear just the counter area
  display.setTextSize(2);
  display.setCursor(0, 40);
  display.print(F("Up: "));
  display.print(millis() / 1000);
  display.print(F("s"));
  display.display();

  delay(1000);
}