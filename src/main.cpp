#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <TFT_eSPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>

#include "yahoo_root_ca.h"

#if __has_include("wifi_config.h")
#include "wifi_config.h"
#else
#define WIFI_SSID ""
#define WIFI_PASSWORD ""
#endif

namespace {

constexpr uint8_t TICKER_COUNT = 4;
constexpr uint8_t PRICE_POINT_COUNT = 40;
constexpr uint8_t ORIENTATION_BUTTON_PIN = 0;
constexpr uint32_t PAGE_INTERVAL_MS = 15000;
constexpr uint32_t DATA_REFRESH_MS = 60000;
constexpr uint32_t BUTTON_DEBOUNCE_MS = 40;

struct TickerInfo {
  const char *symbol;
  const char *name;
};

struct TickerState {
  bool hasData = false;
  float price = 0.0f;
  float changePercent = 0.0f;
  uint64_t dailyVolume = 0;
  float pricePoints[PRICE_POINT_COUNT] = {};
  uint32_t revision = 0;
  char error[36] = {};
};

const TickerInfo tickers[TICKER_COUNT] = {
    {"NVDA", "NVIDIA"},
    {"ANT", "ANTHROPIC"},
    {"SPCX", "SPACEX"},
    {"VOO", "VANGUARD S&P 500"},
};

TFT_eSPI display;
TickerState tickerStates[TICKER_COUNT];
SemaphoreHandle_t stateMutex = nullptr;

bool hasWifiCredentials() {
  return WIFI_SSID[0] != '\0' &&
         strcmp(WIFI_SSID, "your-wifi-name") != 0 &&
         strcmp(WIFI_PASSWORD, "your-wifi-password") != 0;
}

void setTickerError(uint8_t index, const char *message) {
  if (xSemaphoreTake(stateMutex, portMAX_DELAY) == pdTRUE) {
    if (strcmp(tickerStates[index].error, message) != 0) {
      strlcpy(tickerStates[index].error, message,
              sizeof(tickerStates[index].error));
      ++tickerStates[index].revision;
      Serial.printf("%s update: %s\n", tickers[index].symbol, message);
    }
    xSemaphoreGive(stateMutex);
  }
}

bool fetchTicker(uint8_t index) {
  WiFiClientSecure tlsClient;
  tlsClient.setCACert(YAHOO_ROOT_CA);

  HTTPClient http;
  char url[128];
  snprintf(url, sizeof(url),
           "https://query1.finance.yahoo.com/v8/finance/chart/%s?range=1d&interval=5m",
           tickers[index].symbol);

  http.setConnectTimeout(10000);
  http.setTimeout(12000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

  if (!http.begin(tlsClient, url)) {
    setTickerError(index, "Could not start HTTPS request");
    return false;
  }

  http.addHeader("Accept", "application/json");
  http.addHeader("User-Agent",
                 "Mozilla/5.0 (compatible; TTGOStockTicker/1.0)");
  const int statusCode = http.GET();
  if (statusCode != HTTP_CODE_OK) {
    char message[72];
    snprintf(message, sizeof(message), "Yahoo HTTP %d", statusCode);
    setTickerError(index, message);
    http.end();
    return false;
  }

  StaticJsonDocument<512> filter;
  filter["chart"]["result"][0]["meta"]["regularMarketPrice"] = true;
  filter["chart"]["result"][0]["meta"]["regularMarketChangePercent"] = true;
  filter["chart"]["result"][0]["meta"]["regularMarketVolume"] = true;
  filter["chart"]["result"][0]["indicators"]["quote"][0]["close"] = true;
  DynamicJsonDocument document(8192);
  const String responseBody = http.getString();
  http.end();

  const DeserializationError parseError =
      deserializeJson(document, responseBody,
                      DeserializationOption::Filter(filter));
  if (parseError) {
    char message[72];
    snprintf(message, sizeof(message), "Yahoo JSON: %s", parseError.c_str());
    Serial.printf("%s response parse failed (%u bytes), starts with: %.64s\n",
                  tickers[index].symbol,
                  static_cast<unsigned>(responseBody.length()),
                  responseBody.c_str());
    setTickerError(index, message);
    return false;
  }

  JsonArrayConst results =
      document["chart"]["result"].as<JsonArrayConst>();
  if (results.isNull() || results.size() == 0) {
    const char *description =
        document["chart"]["error"]["description"] | "empty chart result";
    Serial.printf("%s Yahoo chart error: %s\n", tickers[index].symbol,
                  description);
    setTickerError(index, "Yahoo returned no result");
    return false;
  }

  JsonVariantConst result = results[0];
  JsonObjectConst meta = result["meta"].as<JsonObjectConst>();
  const float price = meta["regularMarketPrice"] | NAN;
  const float changePercent = meta["regularMarketChangePercent"] | NAN;
  if (isnan(price) || isnan(changePercent)) {
    Serial.printf("%s missing quote fields (price=%s, change=%s)\n",
                  tickers[index].symbol,
                  meta["regularMarketPrice"].isNull() ? "null" : "present",
                  meta["regularMarketChangePercent"].isNull() ? "null"
                                                               : "present");
    setTickerError(index, "Yahoo quote fields missing");
    return false;
  }

  float points[PRICE_POINT_COUNT];
  for (uint8_t i = 0; i < PRICE_POINT_COUNT; ++i) {
    points[i] = NAN;
  }
  JsonArrayConst closes =
      result["indicators"]["quote"][0]["close"].as<JsonArrayConst>();
  const size_t sampleCount = closes.size();
  for (size_t sample = 0; sample < sampleCount; ++sample) {
    if (closes[sample].isNull() || sampleCount == 0) {
      continue;
    }
    const size_t point = sampleCount == 1
                             ? 0
                             : sample * (PRICE_POINT_COUNT - 1) /
                                   (sampleCount - 1);
    points[point] = closes[sample].as<float>();
  }

  const uint64_t dailyVolume =
      meta["regularMarketVolume"].as<uint64_t>();
  if (xSemaphoreTake(stateMutex, portMAX_DELAY) == pdTRUE) {
    TickerState &state = tickerStates[index];
    state.hasData = true;
    state.price = price;
    state.changePercent = changePercent;
    state.dailyVolume = dailyVolume;
    memcpy(state.pricePoints, points, sizeof(points));
    state.error[0] = '\0';
    ++state.revision;
    xSemaphoreGive(stateMutex);
  }
  Serial.printf("%s quote: $%.2f (%+.2f%%), volume %llu\n",
                tickers[index].symbol, price, changePercent,
                static_cast<unsigned long long>(dailyVolume));
  return true;
}

void drawPriceGraph(const TickerState &state) {
  constexpr int16_t graphX = 7;
  constexpr int16_t graphY = 76;
  constexpr int16_t graphWidth = 226;
  constexpr int16_t graphHeight = 37;
  float minimum = INFINITY;
  float maximum = -INFINITY;
  for (uint8_t i = 0; i < PRICE_POINT_COUNT; ++i) {
    if (isfinite(state.pricePoints[i])) {
      minimum = min(minimum, state.pricePoints[i]);
      maximum = max(maximum, state.pricePoints[i]);
    }
  }

  if (!isfinite(minimum) || !isfinite(maximum)) {
    display.setTextColor(TFT_DARKGREY, TFT_BLACK);
    display.drawString("NO INTRADAY PRICE", graphX + 39, graphY + 10, 2);
    return;
  }

  if (maximum - minimum < 0.0001f) {
    const float padding = max(fabsf(maximum) * 0.001f, 0.01f);
    minimum -= padding;
    maximum += padding;
  }

  for (int16_t guide = 0; guide < 3; ++guide) {
    const int16_t y = graphY + guide * (graphHeight - 1) / 2;
    display.drawFastHLine(graphX, y, graphWidth, TFT_DARKGREY);
  }

  int16_t previousX = 0;
  int16_t previousY = 0;
  bool hasPrevious = false;
  const uint16_t lineColor =
      state.changePercent >= 0.0f ? TFT_GREEN : TFT_RED;
  for (uint8_t i = 0; i < PRICE_POINT_COUNT; ++i) {
    const float sample = state.pricePoints[i];
    if (!isfinite(sample)) {
      hasPrevious = false;
      continue;
    }
    const int16_t x =
        graphX + i * (graphWidth - 1) / (PRICE_POINT_COUNT - 1);
    const int16_t y = graphY + graphHeight - 1 -
                      static_cast<int16_t>(
                          (sample - minimum) * (graphHeight - 1) /
                          (maximum - minimum));
    if (hasPrevious) {
      display.drawLine(previousX, previousY, x, y, lineColor);
    } else {
      display.drawPixel(x, y, lineColor);
    }
    previousX = x;
    previousY = y;
    hasPrevious = true;
  }
}

void drawPage(uint8_t index, const TickerState &state, bool wifiConnected) {
  display.fillScreen(TFT_BLACK);
  display.setTextDatum(TL_DATUM);
  display.setTextColor(TFT_CYAN, TFT_BLACK);
  display.drawString(tickers[index].symbol, 7, 4, 4);
  display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  display.drawRightString(tickers[index].name, 232, 10, 2);
  display.drawFastHLine(7, 27, 226, TFT_DARKGREY);

  if (state.hasData) {
    char priceText[24];
    char changeText[20];
    char volumeText[32];
    snprintf(priceText, sizeof(priceText), "$%.2f", state.price);
    snprintf(changeText, sizeof(changeText), "%+.2f%%",
             state.changePercent);
    snprintf(volumeText, sizeof(volumeText), "VOL %llu",
             static_cast<unsigned long long>(state.dailyVolume));

    display.setTextColor(TFT_WHITE, TFT_BLACK);
    display.drawString(priceText, 7, 31, 4);
    display.setTextColor(state.changePercent >= 0.0f ? TFT_GREEN : TFT_RED,
                         TFT_BLACK);
    display.drawRightString(changeText, 232, 39, 2);
    display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    display.drawRightString(volumeText, 232, 55, 2);
    display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    display.drawString("INTRADAY PRICE", 7, 62, 1);
    drawPriceGraph(state);

    const bool stale = state.error[0] != '\0';
    display.setTextColor(stale ? TFT_ORANGE : TFT_GREEN, TFT_BLACK);
    display.drawString(stale ? "STALE" : "LIVE", 7, 119, 1);
  } else {
    display.setTextColor(TFT_WHITE, TFT_BLACK);
    display.drawString("Waiting for quote...", 7, 43, 2);
    display.setTextColor(TFT_ORANGE, TFT_BLACK);
    display.drawString(state.error[0] ? state.error : "Fetching data",
                      7, 67, 1);
  }

  display.setTextColor(wifiConnected ? TFT_GREEN : TFT_RED, TFT_BLACK);
  display.drawRightString(wifiConnected ? "WIFI" : "NO WIFI", 232, 119, 1);
}

void networkTask(void *parameter) {
  (void)parameter;
  if (!hasWifiCredentials()) {
    for (uint8_t i = 0; i < TICKER_COUNT; ++i) {
      setTickerError(i, "Set Wi-Fi in include/wifi_config.h");
    }
    vTaskDelete(nullptr);
  }

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (true) {
    if (WiFi.status() != WL_CONNECTED) {
      for (uint8_t i = 0; i < TICKER_COUNT; ++i) {
        setTickerError(i, "Wi-Fi disconnected");
      }
      WiFi.reconnect();
      const uint32_t waitStarted = millis();
      while (WiFi.status() != WL_CONNECTED &&
             millis() - waitStarted < 15000) {
        vTaskDelay(pdMS_TO_TICKS(500));
      }
      if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("Wi-Fi connected: %s\n", WiFi.localIP().toString().c_str());
      } else {
        Serial.println("Wi-Fi connection timed out; retrying");
      }
    }

    if (WiFi.status() == WL_CONNECTED) {
      if (time(nullptr) < 1704067200) {
        configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
        const uint32_t syncStarted = millis();
        while (time(nullptr) < 1704067200 &&
               millis() - syncStarted < 15000) {
          vTaskDelay(pdMS_TO_TICKS(500));
        }
      }
      if (time(nullptr) < 1704067200) {
        for (uint8_t i = 0; i < TICKER_COUNT; ++i) {
          setTickerError(i, "NTP time required for HTTPS");
        }
        vTaskDelay(pdMS_TO_TICKS(DATA_REFRESH_MS));
        continue;
      }
      for (uint8_t i = 0; i < TICKER_COUNT; ++i) {
        fetchTicker(i);
        vTaskDelay(pdMS_TO_TICKS(300));
      }
    }
    vTaskDelay(pdMS_TO_TICKS(DATA_REFRESH_MS));
  }
}

void displayTask(void *parameter) {
  (void)parameter;
  uint8_t activeTicker = 0;
  uint8_t renderedTicker = TICKER_COUNT;
  uint32_t lastSwitch = millis();
  uint32_t renderedRevision = UINT32_MAX;
  bool renderedWifi = false;
  bool firstRender = true;
  uint8_t rotation = 1;
  bool lastButtonReading = digitalRead(ORIENTATION_BUTTON_PIN);
  bool buttonState = lastButtonReading;
  uint32_t lastDebounceTime = millis();

  while (true) {
    const uint32_t now = millis();
    const bool buttonReading = digitalRead(ORIENTATION_BUTTON_PIN);
    if (buttonReading != lastButtonReading) {
      lastDebounceTime = now;
      lastButtonReading = buttonReading;
    }
    if (now - lastDebounceTime >= BUTTON_DEBOUNCE_MS &&
        buttonReading != buttonState) {
      buttonState = buttonReading;
      if (buttonState == LOW) {
        rotation = rotation == 1 ? 3 : 1;
        display.setRotation(rotation);
        firstRender = true;
      }
    }

    if (now - lastSwitch >= PAGE_INTERVAL_MS) {
      activeTicker = (activeTicker + 1) % TICKER_COUNT;
      lastSwitch = now;
    }

    TickerState snapshot;
    if (xSemaphoreTake(stateMutex, portMAX_DELAY) == pdTRUE) {
      snapshot = tickerStates[activeTicker];
      xSemaphoreGive(stateMutex);
    }

    const bool wifiConnected = WiFi.status() == WL_CONNECTED;
    if (firstRender || activeTicker != renderedTicker ||
        snapshot.revision != renderedRevision ||
        wifiConnected != renderedWifi) {
      drawPage(activeTicker, snapshot, wifiConnected);
      renderedTicker = activeTicker;
      renderedRevision = snapshot.revision;
      renderedWifi = wifiConnected;
      firstRender = false;
    }
    vTaskDelay(pdMS_TO_TICKS(250));
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  pinMode(ORIENTATION_BUTTON_PIN, INPUT_PULLUP);
  stateMutex = xSemaphoreCreateMutex();
  if (stateMutex == nullptr) {
    Serial.println("Failed to create quote-state mutex");
    while (true) {
      delay(1000);
    }
  }

  display.init();
  display.setRotation(1);
  display.fillScreen(TFT_BLACK);
  display.setTextColor(TFT_WHITE, TFT_BLACK);
  display.drawString("Stock ticker starting", 8, 54, 2);

  xTaskCreatePinnedToCore(networkTask, "market-data", 12288, nullptr, 1,
                          nullptr, 0);
  xTaskCreatePinnedToCore(displayTask, "ticker-display", 4096, nullptr, 1,
                          nullptr, 1);
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}
