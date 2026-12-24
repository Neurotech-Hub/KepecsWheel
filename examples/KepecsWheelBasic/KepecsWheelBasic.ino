// This sketch has been validated for no memory leaks.

#include <KepecsWheel.h>
#include <Hublink.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <math.h>

// Initialize KepecsWheel with wheel type 2 (DS3231)
// Use wheel type 1 for PCF8523
KepecsWheel wheel; // Default constructor uses type 2 (DS3231)
Hublink *hublink = nullptr;
bool hublinkReady = false;

int SLEEP_TIME_SECONDS = 30;
int SYNC_EVERY_MINUTES = 2;
int SYNC_FOR_SECONDS = 30;

void waitForUsbSerial()
{
#if ARDUINO_USB_CDC_ON_BOOT && !ARDUINO_USB_MODE
  // TinyUSB needs a moment after boot before the host connection is visible.
  const uint32_t start = millis();
  while (!Serial && millis() - start < 2000)
  {
    delay(10);
  }
#elif ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  const uint32_t start = millis();
  while (!HWCDC::isPlugged() && millis() - start < 2000)
  {
    delay(10);
  }
#endif
}

bool usbSerialConnected()
{
#if ARDUINO_USB_CDC_ON_BOOT && !ARDUINO_USB_MODE
  return (bool)Serial;
#elif ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  return HWCDC::isPlugged();
#else
  return false;
#endif
}

bool readSerialLine(String &line, uint32_t timeoutMs)
{
  line = "";
  const uint32_t start = millis();
  while (millis() - start < timeoutMs)
  {
    while (Serial.available() > 0)
    {
      char c = (char)Serial.read();
      if (c == '\n' || c == '\r')
      {
        if (line.length() > 0)
        {
          line.trim();
          return true;
        }
        continue;
      }
      if (line.length() < 64)
      {
        line += c;
      }
    }
    delay(10);
  }
  return false;
}

bool parseDateTime(const String &text, DateTime &parsed)
{
  int year, month, day, hour, minute, second;
  char extra;
  char separator;
  int matched = sscanf(text.c_str(), "%d-%d-%d%c%d:%d:%d%c",
                       &year, &month, &day, &separator, &hour, &minute, &second, &extra);
  if (matched != 7 || (separator != ' ' && separator != 'T'))
  {
    return false;
  }
  if (year < 2000 || year > 2099 || month < 1 || month > 12 || day < 1 ||
      hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
  {
    return false;
  }

  static const uint8_t daysInMonth[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int maxDay = daysInMonth[month - 1];
  bool leapYear = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
  if (month == 2 && leapYear)
  {
    maxDay = 29;
  }
  if (day > maxDay)
  {
    return false;
  }

  parsed = DateTime(year, month, day, hour, minute, second);
  return true;
}

bool setRtcFromUsb()
{
  Serial.println("Enter datetime as YYYY-MM-DD HH:MM:SS");
  wheel.showUsbWait();
  String input;
  if (!readSerialLine(input, 30000))
  {
    wheel.endUsbWait();
    Serial.println("No datetime received. RTC time unchanged.");
    return false;
  }

  DateTime requested;
  if (!parseDateTime(input, requested))
  {
    wheel.endUsbWait();
    Serial.println("Invalid datetime. Use YYYY-MM-DD HH:MM:SS. RTC time unchanged.");
    return false;
  }

  wheel.endUsbWait();
  wheel.adjustRTC(requested.unixtime());
  Serial.printf("RTC set to: %04d-%02d-%02d %02d:%02d:%02d\n",
                requested.year(), requested.month(), requested.day(),
                requested.hour(), requested.minute(), requested.second());
  return !wheel.rtcNeedsSet();
}

void offerUsbRtcSetting()
{
  if (!usbSerialConnected())
  {
    return;
  }

  Serial.println("USB connected. Enter RTC within 5 s to set the RTC time.");
  wheel.showUsbWait();
  String command;
  if (!readSerialLine(command, 5000) || command != "RTC")
  {
    wheel.endUsbWait();
    Serial.println("RTC time setting skipped.");
    return;
  }

  setRtcFromUsb();
}

void holdUntilRtcSet()
{
  if (!wheel.rtcNeedsSet())
  {
    return;
  }

  Serial.println("RTC time must be set over USB. Enter RTC, then YYYY-MM-DD HH:MM:SS.");
  while (wheel.rtcNeedsSet())
  {
    if (!usbSerialConnected())
    {
      wheel.endUsbWait();
      wheel.pulseGoNoGo();
      continue;
    }

    wheel.showUsbWait();
    if (Serial.available() <= 0)
    {
      delay(10);
      continue;
    }

    String command = Serial.readStringUntil('\n');
    command.trim();
    if (command == "RTC")
    {
      setRtcFromUsb();
    }
  }
  wheel.endUsbWait();
  Serial.println("RTC time accepted.");
}

void onTimestampReceived(uint32_t timestamp)
{
  Serial.println("Received timestamp: " + String(timestamp));
  wheel.adjustRTC(timestamp);
}

void setup()
{
  Serial.begin(115200);
  waitForUsbSerial();
  Serial.println("KepecsWheel Basic Example");
  Serial.printf("Reset reason: %d\n", (int)esp_reset_reason());
  Serial.printf("Wakeup cause: %d\n", (int)esp_sleep_get_wakeup_cause());

  bool wheelReady = wheel.begin();
  if (wheel.powerSafeForStorage())
  {
    offerUsbRtcSetting();
    holdUntilRtcSet();
  }

  if (!wheelReady)
  {
    Serial.println("Failed to initialize KepecsWheel!");
  }

  if (!wheel.readyToLog())
  {
    wheel.haltGoNoGo();
  }

  Serial.println("KepecsWheel initialized successfully!");
  Serial.printf("Battery voltage: %.2fV\n", wheel.getBatteryVoltage());

  // log and increment log count
  wheel.logData();

  // Deep sleep drops RAM, so reload meta.json / Hublink on every wake.
  beginHublink();

  // uses logCount to determine if it should sync
  if (hublinkReady && wheel.shouldSync(SLEEP_TIME_SECONDS, SYNC_EVERY_MINUTES))
  {
    float batteryPercent = wheel.getBatteryPercent();
    int batteryLevel = 0;
    if (!isnan(batteryPercent))
    {
      if (batteryPercent < 0.0f)
      {
        batteryPercent = 0.0f;
      }
      if (batteryPercent > 100.0f)
      {
        batteryPercent = 100.0f;
      }
      batteryLevel = (int)(batteryPercent + 0.5f);
    }
    hublink->setBatteryLevel((uint8_t)batteryLevel);
    hublink->sync(SYNC_FOR_SECONDS); // force sync
  }
  else if (!hublinkReady)
  {
    Serial.println("Skipping sync: Hublink not initialized.");
  }

  // A reset-button or power-on start is the walk-away check. Timer wakes skip this.
  esp_reset_reason_t resetReason = esp_reset_reason();
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_TIMER &&
      (resetReason == ESP_RST_POWERON || resetReason == ESP_RST_EXT))
  {
    wheel.blinkReady();
  }

  // deep sleep
  wheel.sleep(SLEEP_TIME_SECONDS);
}

void loop()
{
  if (wheel.logData())
  {
    Serial.println("Data logged successfully");
  }
  else
  {
    Serial.println("Failed to log data");
  }

  // Sleep for 60 seconds
  wheel.sleep(60);
}

void beginHublink()
{
  if (hublink == nullptr)
  {
    hublink = new Hublink(wheel.getSDCSPin());
  }

  setCpuFrequencyMhz(80);

  if (hublink->begin())
  {
    hublinkReady = true;
    Serial.println("✓ Hublink.");
    hublink->setTimestampCallback(onTimestampReceived);

    // override default values with values from meta.json
    if (hublink->hasMetaKey("wheel", "sleep_time_seconds"))
    {
      SLEEP_TIME_SECONDS = hublink->getMeta<int>("wheel", "sleep_time_seconds");
      Serial.println("SLEEP_TIME_SECONDS: " + String(SLEEP_TIME_SECONDS));
    }
    if (hublink->hasMetaKey("wheel", "sync_every_minutes"))
    {
      SYNC_EVERY_MINUTES = hublink->getMeta<int>("wheel", "sync_every_minutes");
      Serial.println("SYNC_EVERY_MINUTES: " + String(SYNC_EVERY_MINUTES));
    }
    if (hublink->hasMetaKey("wheel", "sync_for_seconds"))
    {
      SYNC_FOR_SECONDS = hublink->getMeta<int>("wheel", "sync_for_seconds");
      Serial.println("SYNC_FOR_SECONDS: " + String(SYNC_FOR_SECONDS));
    }
  }
  else
  {
    hublinkReady = false;
    Serial.println("✗ Hublink Failed.");
  }
}
