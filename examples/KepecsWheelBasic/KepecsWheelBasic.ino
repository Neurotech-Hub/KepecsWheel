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

  if (!wheel.begin())
  {
    if (!wheel.powerSafeForStorage())
    {
      Serial.println("Power unsafe for storage; retrying after deep sleep.");
      wheel.sleepForPowerRetry();
    }

    Serial.println("Failed to initialize KepecsWheel!");
    wheel.sleep(KepecsWheel::kPowerRetrySleepSeconds);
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
