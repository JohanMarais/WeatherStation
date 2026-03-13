// Sleep + partial updates weather station + persistent Joke + Time display
// FireBeetle ESP32 + WeAct 2.9" (SSD1680 / 296x128) + AHT20 + BMP280
// Display class: GxEPD2_290_BS
// NOTE: Edit WiFi credentials and BAT ADC divider to match your hardware.
// J Marais
// March 2026

#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <esp_sleep.h>
#include <time.h>

#include <Adafruit_AHTX0.h>
#include <Adafruit_BMP280.h>
#include <GxEPD2_BW.h>

// -------------------- USER SETTINGS --------------------
const char* ssid     = "Skoolhuis";
const char* password = "JKJRaj2006";

const uint32_t SLEEP_SECONDS = 10;            // wake every 60s
const uint32_t JOKE_PERIOD_MINUTES = 5;
const uint32_t JOKE_EVERY_N_WAKES = 5; //(JOKE_PERIOD_MINUTES * 60) / SLEEP_SECONDS;

const char* JOKE_URL = "https://v2.jokeapi.dev/joke/Any?safe-mode";

// I2C pins
const int I2C_SDA = 21;
const int I2C_SCL = 22;

// Battery ADC (divider)
#define BAT_ADC_PIN 35
const float R_TOP = 220.0f;   // top resistor (kΩ)
const float R_BOT = 100.0f;   // bottom resistor (kΩ)
const float VBAT_DANGER = 3.30f;   // low battery threshold

// -------------------- E-INK PINS --------------------
#define CS_PIN   15
#define DC_PIN   5
#define RES_PIN  13
#define BUSY_PIN 14

GxEPD2_BW<GxEPD2_290_BS, GxEPD2_290_BS::HEIGHT>
display(GxEPD2_290_BS(CS_PIN, DC_PIN, RES_PIN, BUSY_PIN));

// -------------------- SENSORS --------------------
Adafruit_AHTX0 aht;
Adafruit_BMP280 bmp;

// -------------------- RTC state (survives deep sleep) --------------------
RTC_DATA_ATTR uint32_t wakeCount = 0;
RTC_DATA_ATTR char lastJoke[600] = "No joke yet - will appear after fetch.";

// software clock: seconds since epoch (kept in RTC mem)
RTC_DATA_ATTR time_t rtcEpoch = 0;
RTC_DATA_ATTR bool timeValid = false;
RTC_DATA_ATTR uint32_t fullRefreshCounter =0;

// -------------------- Layout (STACKED, NO OVERLAP) --------------------
// screen 296 x 128 (rotation = 1)
const int16_t TOP_X = 0;
const int16_t TOP_Y = 0;
const int16_t TOP_W = 296;
const int16_t TOP_H = 30;     // top bar height

const int16_t SEN_X = 0;
const int16_t SEN_Y = TOP_Y + TOP_H+5;   // 26
const int16_t SEN_W = 296;
const int16_t SEN_H = 40;     // sensor area height (safe)

const int16_t JOKE_X = 0;
const int16_t JOKE_Y = SEN_Y + SEN_H;  // 62
const int16_t JOKE_W = 296;
const int16_t JOKE_H = 128 - JOKE_Y;   // remainder

// -------------------- Helpers --------------------
float readBatteryVoltage()
{
  analogSetPinAttenuation(BAT_ADC_PIN, ADC_11db);
  uint32_t mv = analogReadMilliVolts(BAT_ADC_PIN);
  float v_adc = mv / 1000.0f;
  float v_bat = v_adc * ((R_TOP + R_BOT) / R_BOT);
  return v_bat;
}

int batteryPercentFromVoltage(float v)
{
  float pct = (v - 3.30f) / (4.20f - 3.30f) * 100.0f;
  int p = (int)(pct + 0.5f);
  if (p < 0) p = 0;
  if (p > 100) p = 100;
  return p;
}

void sanitizeAscii(char* s)
{
  for (size_t i = 0; s[i] != '\0'; i++)
  {
    unsigned char c = (unsigned char)s[i];
    if ((c < 32 || c > 126) && c != '\n' && c != '\r' && c != '\t') s[i] = ' ';
  }
}

bool connectWiFi(uint32_t timeoutMs)
{
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < timeoutMs) { delay(200); }
  return WiFi.status() == WL_CONNECTED;
}
void disconnectWiFi() { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); }

// -------------------- Time (NTP) --------------------
// Use a UK-friendly TZ string to show Europe/London local time with DST
// If you prefer UTC, replace tz string with "UTC0" or use configTime(0,0,...)
const char* TZ_USR = "GMT0BST,M3.5.0/1,M10.5.0/2"; // Europe/London DST rules

bool syncTimeFromNtp(uint32_t timeoutMs = 8000)
{
  // configure TZ and NTP servers
  configTzTime(TZ_USR, "pool.ntp.org", "time.nist.gov");
  struct tm timeinfo;
  uint32_t start = millis();
  while ((millis() - start) < timeoutMs)
  {
    if (getLocalTime(&timeinfo, 1000))
    {
      rtcEpoch = mktime(&timeinfo);
      timeValid = true;
      return true;
    }
  }
  return false;
}

void formatDateTime(char* dateBuf, size_t dateLen, char* timeBuf, size_t timeLen)
{
  if (!timeValid || rtcEpoch == 0) {
    strncpy(dateBuf, "-- --- ----", dateLen);
    dateBuf[dateLen-1] = '\0';
    strncpy(timeBuf, "--:--", timeLen);
    timeBuf[timeLen-1] = '\0';
    return;
  }
  struct tm t;
  localtime_r(&rtcEpoch, &t);
  strftime(dateBuf, dateLen, "%d %b %Y", &t);
  strftime(timeBuf, timeLen, "%H:%M", &t);
}

// -------------------- Drawing primitives --------------------
void drawBatteryIconAt(int16_t x, int16_t y, int pct)
{
  const int16_t BAT_W = 34;
  const int16_t BAT_H = 14;
  pct = constrain(pct, 0, 100);
  display.drawRect(x, y, BAT_W, BAT_H, GxEPD_BLACK);
  const int16_t nubW = 3, nubH = 6;
  display.drawRect(x + BAT_W, y + (BAT_H - nubH)/2, nubW, nubH, GxEPD_BLACK);
  const int16_t pad = 2;
  const int16_t innerX = x + pad;
  const int16_t innerY = y + pad;
  const int16_t innerW = BAT_W - 2*pad;
  const int16_t innerH = BAT_H - 2*pad;
  display.fillRect(innerX, innerY, innerW, innerH, GxEPD_WHITE);
  int16_t fillW = (innerW * pct) / 100;
  if (fillW > 0) display.fillRect(innerX, innerY, fillW, innerH, GxEPD_BLACK);
}

// Simple wrapper that draws wrapped text but limits number of lines to fit area
void drawWrappedTextLimited(const char* text, int16_t x, int16_t y, int16_t maxWidth, int16_t lineHeight, int maxLines)
{
  String s(text);
  s.replace("\r", " ");
  s.replace("\n", " ");
  int lineCount = 0;
  String line = "";
  int start = 0;
  while (start < (int)s.length() && lineCount < maxLines)
  {
    int space = s.indexOf(' ', start);
    if (space < 0) space = s.length();
    String word = s.substring(start, space);
    String test = line;
    if (test.length()) test += " ";
    test += word;
    int16_t bx, by; uint16_t bw, bh;
    display.getTextBounds(test, x, y + lineCount * lineHeight, &bx, &by, &bw, &bh);
    if (bw > (uint16_t)maxWidth && line.length())
    {
      display.setCursor(x, y + lineCount * lineHeight);
      display.print(line);
      line = word;
      lineCount++;
    }
    else
    {
      line = test;
    }
    start = space + 1;
  }
  if (lineCount < maxLines && line.length())
  {
    display.setCursor(x, y + lineCount * lineHeight);
    display.print(line);
    lineCount++;
  }
  // if truncated, do nothing (keeps layout safe)
}

// -------------------- Partial region updates --------------------
void updateTopRowPartial(float vbat, int pct, bool wifiOK, bool didFetchJoke)
{
  char dateStr[16], timeStr[8];
  formatDateTime(dateStr, sizeof(dateStr), timeStr, sizeof(timeStr));

  display.setPartialWindow(TOP_X, TOP_Y, TOP_W, TOP_H);
  display.firstPage();
  do {
    display.fillRect(TOP_X, TOP_Y, TOP_W, TOP_H, GxEPD_WHITE);
    display.setTextColor(GxEPD_BLACK);
    display.setFont(NULL);
    display.setTextSize(1);

    // Left: wake count + WiFi + J marker
    display.setCursor(4, TOP_Y + 16);
    display.print("W:");
    display.print(wakeCount);

    display.setCursor(64, TOP_Y + 16);
    display.print("WiFi:");
    display.print(wifiOK ? "OK" : "NO");

    display.setCursor(140, TOP_Y + 16);
    display.print("J:");
    display.print(didFetchJoke ? "NEW" : "-");

    // Right side: date/time (two small lines)
    display.setCursor(184, TOP_Y + 10);
    display.print(dateStr);        // e.g. "12 Mar 2026"
    display.setCursor(184, TOP_Y + 22);
    display.print(timeStr);        // e.g. "14:32"

    // battery numeric and icon
    display.setCursor(232, TOP_Y + 22);
    display.print(vbat, 2);
    display.print("V");
    drawBatteryIconAt(TOP_W - 40, TOP_Y + 6, pct);

  } while (display.nextPage());
}

void updateSensorsPartial(float tC, float rh, float p_hPa, bool lowBat)
{
  display.setFont(NULL);
  display.setTextSize(1);
  int16_t y1 = SEN_Y + 14; // temp
  int16_t y2 = SEN_Y + 28; // RH
  int16_t y3 = SEN_Y + 42; // pressure
  y3 = SEN_Y + 40; 
  display.setPartialWindow(SEN_X, SEN_Y, SEN_W, SEN_H);
  display.firstPage();
  do {
    display.fillRect(SEN_X, SEN_Y, SEN_W, SEN_H, GxEPD_WHITE);
    display.setTextColor(GxEPD_BLACK);
    display.setFont(NULL);
    display.setTextSize(1);

    // sensor lines (careful Y baselines are inside SEN_H)
    int16_t baseY = SEN_Y + 10; // top margin inside sensor area, raised a bit
    display.setCursor(8, y1);
    display.print("Temp: ");
    if (isnan(tC)) display.print("--");
    else { display.print(tC, 1); display.print(" C"); }

    display.setCursor(8, y2);
    display.print("RH:   ");
    if (isnan(rh)) display.print("--");
    else { display.print(rh, 1); display.print(" %"); }

    display.setCursor(140, y2);
    display.print("Pres: ");
    if (isnan(p_hPa)) display.print("--");
    else { display.print(p_hPa, 1); display.print(" hPa"); }

    if (lowBat)
    {
      display.setCursor(SEN_W - 68, baseY + 24);
      display.print("LOW BATT");
    }

  } while (display.nextPage());
}

void updateJokePartial()
{
  display.setPartialWindow(JOKE_X, JOKE_Y, JOKE_W, JOKE_H);
  display.firstPage();
  do {
    display.fillRect(JOKE_X, JOKE_Y, JOKE_W, JOKE_H, GxEPD_WHITE);
    display.setTextColor(GxEPD_BLACK);
    display.setFont(NULL);
    display.setTextSize(1);

    // small separator inside joke area
    display.drawLine(JOKE_X + 2, JOKE_Y + 2, JOKE_X + JOKE_W - 3, JOKE_Y + 2, GxEPD_BLACK);

    int16_t textX = JOKE_X + 6;
    int16_t textY = JOKE_Y + 12;
    int16_t maxW = JOKE_W - 12;
    int16_t lineH = 12;
    int maxLines = (JOKE_H - 18) / lineH;
    drawWrappedTextLimited(lastJoke, textX, textY, maxW, lineH, maxLines);

  } while (display.nextPage());
}

// -------------------- Fetch joke into RTC buffer --------------------
bool fetchJokeIntoBuffer()
{
  if (WiFi.status() != WL_CONNECTED) return false;

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient https;
  if (!https.begin(client, JOKE_URL)) return false;

  int code = https.GET();
  if (code != 200) { https.end(); return false; }
  String payload = https.getString();
  https.end();

  StaticJsonDocument<2048> doc;
  if (deserializeJson(doc, payload)) return false;

  const char* type = doc["type"] | "";
  String out;
  if (strcmp(type, "single") == 0) {
    out = String((const char*)(doc["joke"] | ""));
  } else {
    const char* setup = doc["setup"] | "";
    const char* delivery = doc["delivery"] | "";
    out = String(setup);
    if (strlen(delivery)) { out += " / "; out += delivery; }
  }

  out.trim();
  if (out.length() == 0) out = "No joke text";

  size_t n = out.length();
  if (n > sizeof(lastJoke) - 1) n = sizeof(lastJoke) - 1;
  memcpy(lastJoke, out.c_str(), n);
  lastJoke[n] = '\0';
  sanitizeAscii(lastJoke);

  return true;
}

// -------------------- Main flow --------------------
void setup()
{
  Serial.begin(115200);
  delay(50);

  // increment wake counter
  wakeCount++;

  // Advance software clock by sleep interval if we've previously synced
  if (timeValid && rtcEpoch != 0) {
    rtcEpoch += SLEEP_SECONDS;
  }

  // I2C
  Wire.begin(I2C_SDA, I2C_SCL);

  // sensors init
  if (!aht.begin()) Serial.println("AHT20 not found!");
  if (!bmp.begin(0x76) && !bmp.begin(0x77)) Serial.println("BMP280 not found!");

  // display init
  bool doFull = (fullRefreshCounter % 50 ==0);
  fullRefreshCounter++;
  display.init(115200, !doFull ? false : true, 2, false); // only do a full screen refersh every 50 cycles to prevent gosting buildup
  display.setRotation(1);

  // read sensors
  sensors_event_t humEvent, tempEvent;
  aht.getEvent(&humEvent, &tempEvent);
  float tC = tempEvent.temperature;
  float rh = humEvent.relative_humidity;
  float p_hPa = bmp.readPressure() / 100.0f;

  // battery
  float vbat = readBatteryVoltage();
  int pct = batteryPercentFromVoltage(vbat);
  bool lowBat = (vbat <= VBAT_DANGER);

  // Determine if we should fetch a new joke now
  bool shouldFetchJoke = (JOKE_EVERY_N_WAKES > 0) && (wakeCount % JOKE_EVERY_N_WAKES == 0);
  bool didFetch = false;
  bool wifiOK = false;

  if (shouldFetchJoke && !lowBat) {
    wifiOK = connectWiFi(12000);
    if (wifiOK) {
      // Sync time via NTP while we have WiFi
      if (syncTimeFromNtp(8000)) {
        Serial.println("NTP sync OK");
      } else {
        Serial.println("NTP sync failed");
      }
      didFetch = fetchJokeIntoBuffer();
    }
    disconnectWiFi();
  }

  // Always redraw TOP and SENSORS every wake (partial updates)
  updateTopRowPartial(vbat, pct, wifiOK, didFetch);
  updateSensorsPartial(tC, rh, p_hPa, lowBat);

  // Always redraw joke area from lastJoke (persisted in RTC)
  updateJokePartial();

  // Go to deep sleep
  esp_sleep_enable_timer_wakeup((uint64_t)SLEEP_SECONDS * 1000000ULL);
  Serial.println("Sleeping...");
  delay(50);
  esp_deep_sleep_start();
}

void loop() {
  // never reached
}

