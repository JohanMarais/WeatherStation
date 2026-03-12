// Teacher test: Sensors -> E-Ink -> WiFi -> JokeAPI
// Hardware: FireBeetle ESP32 v4 + WeAct 2.9" E-ink (SSD1680, 296x128) + AHT20 + BMP280
// Display class: GxEPD2_290_BS (works with DEPG0290BS / SSD1680-family panels)
// added battery monitoring on pin 35 via voltage divider with 100kohm to GND and 220kohm to BAT+

#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

#include <Adafruit_AHTX0.h>
#include <Adafruit_BMP280.h>

#include <GxEPD2_BW.h>
// -------------------- E-ink pins (your known-working mapping) --------------------
#define CS_PIN   15
#define DC_PIN   5
#define RES_PIN  13
#define BUSY_PIN 14
GxEPD2_BW<GxEPD2_290_BS, GxEPD2_290_BS::HEIGHT>
display(GxEPD2_290_BS(CS_PIN, DC_PIN, RES_PIN, BUSY_PIN));
// -------------------- WiFi --------------------
const char* ssid     = "iPhone";
const char* password = "ninonisdiebest";

//============== battery monitor
#define BAT_pin 35
static unsigned long lastBatUpdate = 0;
const unsigned long BAT_INTERVAL_MS = 1000;
static int lastPct = -1;

// --- Battery icon position/size (top-right) ---
const int16_t BAT_W = 34;
const int16_t BAT_H = 14;
const int16_t BAT_X = 296 - BAT_W - 4;   // 4px margin from right
const int16_t BAT_Y = 2;                 // 2px margin from top

// levelPct: 0..100
void drawBatteryIcon(int levelPct)
{
  levelPct = constrain(levelPct, 0, 100);

  // Outline
  display.drawRect(BAT_X, BAT_Y, BAT_W, BAT_H, GxEPD_BLACK);

  // Terminal (little nub on the right)
  const int16_t nubW = 3;
  const int16_t nubH = 6;
  const int16_t nubX = BAT_X + BAT_W;
  const int16_t nubY = BAT_Y + (BAT_H - nubH) / 2;
  display.drawRect(nubX, nubY, nubW, nubH, GxEPD_BLACK);

  // Inner fill area
  const int16_t pad = 2;
  const int16_t innerX = BAT_X + pad;
  const int16_t innerY = BAT_Y + pad;
  const int16_t innerW = BAT_W - 2 * pad;
  const int16_t innerH = BAT_H - 2 * pad;

  // Clear inside first
  display.fillRect(innerX, innerY, innerW, innerH, GxEPD_WHITE);

  // Fill amount
  int16_t fillW = (innerW * levelPct) / 100;
  if (fillW > 0)
    display.fillRect(innerX, innerY, fillW, innerH, GxEPD_BLACK);
}

//Call this whenever your battery value changes:
void updateBatteryCornerPartial(int levelPct)
{
  // Partial window must include BOTH the battery body and the nub
  const int16_t WIN_X = BAT_X;
  const int16_t WIN_Y = BAT_Y;
  const int16_t WIN_W = BAT_W + 3; // + nub width
  const int16_t WIN_H = BAT_H;

  display.setPartialWindow(WIN_X, WIN_Y, WIN_W, WIN_H);

  display.firstPage();
  do {
    // Clear the area (important, otherwise old pixels can remain)
    display.fillRect(WIN_X, WIN_Y, WIN_W, WIN_H, GxEPD_WHITE);

    // Draw icon
    drawBatteryIcon(levelPct);

  } while (display.nextPage());
}
int batteryPercentFromVoltage(float v)
{
// Simple LiPo mapping (approx)
// 4.20V = 100%, 3.30V = 0%
float pct = (v - 3.30f) / (4.20f - 3.30f) * 100.0f;
return constrain((int)(pct + 0.5f), 0, 100);
}
//==================== end Battery monitor ==================


// -------------------- Sensors --------------------
Adafruit_AHTX0 aht;
Adafruit_BMP280 bmp;  // I2C

// -------------------- JokeAPI (safe mode) --------------------
const char* JOKE_URL = "https://v2.jokeapi.dev/joke/Any?safe-mode";

// -------------------- Timers --------------------
unsigned long lastSensorUpdate = 0;
const unsigned long SENSOR_INTERVAL_MS = 10000;   // update sensors every 10s

unsigned long lastJokeUpdate = 0;
const unsigned long JOKE_INTERVAL_MS = 60000;     // update joke every 60s

// -------------------- State --------------------
float tC = NAN;
float rh = NAN;
float p_hPa = NAN;
String lastJoke = "Connecting...";

// -------------------- Helpers: UTF-8 cleanup (prevents weird characters) --------------------
void stripUtf8Bom(String &s)
{
  if (s.length() >= 3 &&
      (uint8_t)s[0] == 0xEF &&
      (uint8_t)s[1] == 0xBB &&
      (uint8_t)s[2] == 0xBF)
  {
    s.remove(0, 3);
  }
}

void sanitizeAscii(String &s)
{
  stripUtf8Bom(s);

  // Common smart punctuation → ASCII
  s.replace("“", "\""); s.replace("”", "\"");
  s.replace("‘", "'");  s.replace("’", "'");
  s.replace("–", "-");  s.replace("—", "-");
  s.replace("…", "...");

  // Remove remaining non-ASCII bytes
  for (int i = 0; i < s.length(); )
  {
    if ((uint8_t)s[i] < 0x80) i++;
    else s.remove(i, 1);
  }
}

// -------------------- Simple text wrap for the display --------------------
void drawWrappedText(const String &text, int16_t x, int16_t y, int16_t maxWidth, int16_t lineHeight)
{
  String line;
  int start = 0;

  while (start < (int)text.length())
  {
    int space = text.indexOf(' ', start);
    if (space == -1) space = text.length();

    String word = text.substring(start, space);

    // If word itself is huge, force it (simple approach)
    String test = line;
    if (test.length()) test += " ";
    test += word;

    int16_t bx, by; uint16_t bw, bh;
    display.getTextBounds(test, x, y, &bx, &by, &bw, &bh);

    if (bw > (uint16_t)maxWidth && line.length())
    {
      display.setCursor(x, y);
      display.print(line);
      y += lineHeight;
      line = word;
    }
    else
    {
      line = test;
    }

    start = space + 1;
  }

  if (line.length())
  {
    display.setCursor(x, y);
    display.print(line);
  }
}

// -------------------- Read sensors --------------------
void updateSensors()
{
  sensors_event_t humEvent, tempEvent;
  aht.getEvent(&humEvent, &tempEvent);

  tC = tempEvent.temperature;
  rh = humEvent.relative_humidity;

  // BMP280 pressure
  p_hPa = bmp.readPressure() / 100.0F;

  // Serial output
  Serial.print("Temp: "); Serial.print(tC, 1); Serial.print(" C  | ");
  Serial.print("RH: ");   Serial.print(rh, 1); Serial.print(" %  | ");
  Serial.print("P: ");    Serial.print(p_hPa, 1); Serial.println(" hPa");
}

// -------------------- Fetch JokeAPI joke --------------------
String fetchJoke()
{
  if (WiFi.status() != WL_CONNECTED)
    return "WiFi not connected";

  WiFiClientSecure client;
  client.setInsecure(); // classroom/demo: avoid cert issues

  HTTPClient https;
  if (!https.begin(client, JOKE_URL))
    return "HTTPS begin failed";

  int code = https.GET();
  if (code != 200)
  {
    https.end();
    return String("HTTP error ") + code;
  }

  String payload = https.getString();
  https.end();

  StaticJsonDocument<2048> doc;
  DeserializationError err = deserializeJson(doc, payload);
  if (err)
    return "JSON parse failed";

  bool apiErr = doc["error"] | false;
  if (apiErr)
    return "API returned error";

  const char* type = doc["type"] | "";
  String out;

  if (strcmp(type, "single") == 0)
  {
    out = String((const char*)(doc["joke"] | ""));
  }
  else if (strcmp(type, "twopart") == 0)
  {
    const char* setup = doc["setup"] | "";
    const char* delivery = doc["delivery"] | "";
    out = String(setup);
    if (strlen(delivery))
    {
      out += "\n";
      out += delivery;
    }
  }
  else
  {
    out = "Unknown joke type";
  }

  sanitizeAscii(out);
  return out;
}

// -------------------- Draw the screen --------------------
void drawScreen()
{
  // Built-in small font so we can fit more text easily
  display.setFont(NULL);
  display.setTextSize(1);

  display.firstPage();
  do
  {
    display.fillScreen(GxEPD_WHITE);
    display.setTextColor(GxEPD_BLACK);

    // Title
    display.setCursor(10, 12);
    display.print("Weather Station");

    // Sensor lines
    display.setCursor(10, 32);
    display.print("Temp: ");
    if (isnan(tC)) display.print("--");
    else { display.print(tC, 1); display.print(" C"); }

    display.setCursor(10, 48);
    display.print("RH:   ");
    if (isnan(rh)) display.print("--");
    else { display.print(rh, 1); display.print(" %"); }

    display.setCursor(10, 64);
    display.print("Pres: ");
    if (isnan(p_hPa)) display.print("--");
    else { display.print(p_hPa, 1); display.print(" hPa"); }

    // WiFi status
    display.setCursor(10, 80);
    display.print("WiFi: ");
    display.print((WiFi.status() == WL_CONNECTED) ? "OK" : "NO");

    // Joke area
    display.drawLine(0, 86, 296, 86, GxEPD_BLACK);
    drawWrappedText(lastJoke, 10, 100, 276, 12);

  } while (display.nextPage());
}

// -------------------- Setup --------------------
void setup()
{
  Serial.begin(115200);
  delay(200);

  pinMode(BAT_pin, INPUT);

  // I2C
  Wire.begin(21, 22);

  // Sensors init
  if (!aht.begin())
    Serial.println("AHT20 not found!");
  // Try both common BMP280 addresses
  if (!bmp.begin(0x76) && !bmp.begin(0x77))
    Serial.println("BMP280 not found!");

  // Display init
  display.init(115200, true, 2, false);
  display.setRotation(1);

  // WiFi connect
  WiFi.begin(ssid, password);
  Serial.print("Connecting to WiFi");
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 15000)
  {
    delay(500);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED)
  {
    Serial.print("WiFi OK, IP: ");
    Serial.println(WiFi.localIP());
    lastJoke = "WiFi connected. Fetching joke...";
  }
  else
  {
    Serial.println("WiFi connect timeout");
    lastJoke = "WiFi not connected.";
  }

  // First sensor read + first screen
  updateSensors();
  drawScreen();

  // First joke fetch (if WiFi)
  if (WiFi.status() == WL_CONNECTED)
  {
    lastJoke = fetchJoke();
    drawScreen();
  }

  lastSensorUpdate = millis();
  lastJokeUpdate = millis();
}

// -------------------- Loop --------------------
void loop()
{
  unsigned long now = millis();

  // Update sensors periodically
  if (now - lastSensorUpdate >= SENSOR_INTERVAL_MS)
  {
    lastSensorUpdate = now;
    updateSensors();
    drawScreen();
  }

  // Update joke periodically
  if (now - lastJokeUpdate >= JOKE_INTERVAL_MS)
  {
    lastJokeUpdate = now;
    lastJoke = fetchJoke();
    drawScreen();
  }


  if (millis() - lastBatUpdate >= BAT_INTERVAL_MS)
  {
    lastBatUpdate = millis();
    //int raw = analogRead(BAT_pin);
    //float adcVoltage = raw *(3.3 / 4095.0);
    analogSetPinAttenuation(BAT_pin, ADC_11db);
    uint32_t mv = analogReadMilliVolts(BAT_pin);
    float adcVoltage = mv / 1000.0;
    float BatVoltage = adcVoltage * ((220.0 + 100.0) / 100.0);
    Serial.print("Battery: ");
    Serial.println(BatVoltage);
     int pct = batteryPercentFromVoltage(BatVoltage);

    if (pct != lastPct) {
      updateBatteryCornerPartial(pct);
      lastPct = pct;
    }
  }
}
