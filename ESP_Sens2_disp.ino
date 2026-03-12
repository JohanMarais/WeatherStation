// Teacher test: Sensors -> E-Ink -> WiFi -> JokeAPI
// Hardware: FireBeetle ESP32 v4 + WeAct 2.9" E-ink (SSD1680, 296x128) + AHT20 + BMP280
// Display class: GxEPD2_290_BS (works with DEPG0290BS / SSD1680-family panels)

#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

#include <Adafruit_AHTX0.h>
#include <Adafruit_BMP280.h>

#include <GxEPD2_BW.h>

// -------------------- WiFi --------------------
const char* ssid     = "iPhone";
const char* password = "ninonisdiebest";

// -------------------- E-ink pins (your known-working mapping) --------------------
#define CS_PIN   15
#define DC_PIN   5
#define RES_PIN  13
#define BUSY_PIN 14

GxEPD2_BW<GxEPD2_290_BS, GxEPD2_290_BS::HEIGHT>
display(GxEPD2_290_BS(CS_PIN, DC_PIN, RES_PIN, BUSY_PIN));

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
}
