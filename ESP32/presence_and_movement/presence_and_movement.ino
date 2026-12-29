#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_wifi.h>
#include <TFT_eSPI.h>
#include <math.h>

const char* WIFI_SSID = "BELL715";
const char* WIFI_PASS = "Salamat#2019";

#define WINDOW_SIZE 25       // 0.5s sliding window at 50 Hz
#define MOTION_THRESHOLD 2.5 // Adjust after watching empty-room baseline

TFT_eSPI tft = TFT_eSPI();
WiFiUDP udp;
IPAddress gatewayIP;

volatile float latestAmpStd = 0.0;
volatile bool newFrame = false;

float history[WINDOW_SIZE];
int histIdx = 0;
bool bufferFull = false;
unsigned long lastPingMs = 0;

// Graph area for 320x240 landscape
const int GRAPH_X = 10;
const int GRAPH_Y = 55;
const int GRAPH_W = 300;
const int GRAPH_H = 170;
int plotX = 0;
int prevY = GRAPH_Y + GRAPH_H;

void csiCallback(void *ctx, wifi_csi_info_t *info) {
  if (!info || !info->buf || info->len < 128) return;

  int8_t *buf = info->buf;
  int numSubcarriers = info->len / 2;
  float amps[64];
  int count = 0;
  float sum = 0;

  for (int i = 4; i < numSubcarriers && count < 64; i++) {
    if (i == 32) continue; // Skip DC subcarrier
    float imag = (float)buf[i * 2];
    float real = (float)buf[i * 2 + 1];
    float amp = sqrtf(real * real + imag * imag);
    amps[count++] = amp;
    sum += amp;
  }

  if (count == 0) return;
  float mean = sum / count;
  float sqDiffSum = 0;
  for (int i = 0; i < count; i++) {
    float diff = amps[i] - mean;
    sqDiffSum += diff * diff;
  }

  latestAmpStd = sqrtf(sqDiffSum / count);
  newFrame = true;
}

void drawThresholdLine() {
  int threshY = GRAPH_Y + GRAPH_H - (int)((MOTION_THRESHOLD / 8.0f) * GRAPH_H);
  for (int x = GRAPH_X; x < GRAPH_X + GRAPH_W; x += 6) {
    tft.drawFastHLine(x, threshY, 3, TFT_YELLOW);
  }
}

void setup() {
  Serial.begin(115200);

  tft.init();
  tft.setRotation(1);
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString("Connecting to Wi-Fi...", 20, 20, 2);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false); // Prevent Wi-Fi power-save stalls
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) {
    delay(250);
  }

  gatewayIP = WiFi.gatewayIP();
  udp.begin(12345);

  tft.fillScreen(TFT_BLACK);
  tft.drawRect(GRAPH_X - 1, GRAPH_Y - 1, GRAPH_W + 2, GRAPH_H + 2, TFT_DARKGREY);
  drawThresholdLine();

  wifi_csi_config_t csiConfig = {};
  csiConfig.lltf_en = true;
  csiConfig.htltf_en = true;
  csiConfig.stbc_htltf2_en = true;
  csiConfig.ltf_merge_en = true;
  csiConfig.channel_filter_en = true;
  csiConfig.manu_scale = false;

  esp_wifi_set_csi_config(&csiConfig);
  esp_wifi_set_csi_rx_cb(&csiCallback, NULL);
  esp_wifi_set_csi(true);
}

void loop() {
  // Send a tiny UDP packet to the router every 20 ms (50 Hz) to elicit replies
  if (millis() - lastPingMs >= 20) {
    lastPingMs = millis();
    udp.beginPacket(gatewayIP, 12345);
    udp.write((uint8_t)0x01);
    udp.endPacket();
  }

  if (!newFrame) return;
  newFrame = false;

  history[histIdx] = latestAmpStd;
  histIdx = (histIdx + 1) % WINDOW_SIZE;
  if (histIdx == 0) bufferFull = true;
  if (!bufferFull) return;

  float winMean = 0;
  for (int i = 0; i < WINDOW_SIZE; i++) winMean += history[i];
  winMean /= WINDOW_SIZE;

  float winVar = 0;
  for (int i = 0; i < WINDOW_SIZE; i++) {
    float d = history[i] - winMean;
    winVar += d * d;
  }
  float turbulence = sqrtf(winVar / WINDOW_SIZE);
  bool occupied = (turbulence > MOTION_THRESHOLD);

  // Update status banner
  tft.fillRect(10, 8, 300, 38, occupied ? TFT_RED : TFT_DARKGREEN);
  tft.setTextColor(TFT_WHITE, occupied ? TFT_RED : TFT_DARKGREEN);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(occupied ? "PRESENCE DETECTED" : "ROOM CLEAR", 160, 27, 4);

  // Sweep waveform cursor across graph
  int clearX = GRAPH_X + ((plotX + 2) % GRAPH_W);
  tft.drawFastVLine(clearX, GRAPH_Y, GRAPH_H, TFT_BLACK);
  drawThresholdLine();

  float clamped = constrain(turbulence, 0.0f, 8.0f);
  int curY = GRAPH_Y + GRAPH_H - (int)((clamped / 8.0f) * GRAPH_H);

  if (plotX > 0) {
    tft.drawLine(GRAPH_X + plotX - 1, prevY, GRAPH_X + plotX, curY, occupied ? TFT_RED : TFT_CYAN);
  }
  prevY = curY;
  plotX = (plotX + 1) % GRAPH_W;
}