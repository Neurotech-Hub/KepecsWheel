#include <Hublink.h>
#include <KepecsWheel.h>
#include <esp_heap_caps.h>

// USB memory test: compare heap across deep-sleep wakes and across stages of one wake.
RTC_DATA_ATTR bool memPreviousValid = false;
RTC_DATA_ATTR uint32_t memPreviousFreeHeap = 0;
RTC_DATA_ATTR uint32_t memPreviousMinFreeHeap = 0;
RTC_DATA_ATTR uint32_t memWakeCount = 0;
bool memUsbAtInit = false;

bool usbConnectedAtInit() {
#if ARDUINO_USB_CDC_ON_BOOT && !ARDUINO_USB_MODE
  // TinyUSB needs a moment after boot before the host connection is visible.
  const uint32_t start = millis();
  while (!Serial && millis() - start < 2000) {
    delay(10);
  }
  return (bool)Serial;
#elif ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  const uint32_t start = millis();
  while (!HWCDC::isPlugged() && millis() - start < 2000) {
    delay(10);
  }
  return HWCDC::isPlugged();
#else
  return false;
#endif
}

void printMemoryStats(const char *stage) {
  if (!memUsbAtInit) {
    return;
  }

  const uint32_t freeHeap = ESP.getFreeHeap();
  const uint32_t minFreeHeap = ESP.getMinFreeHeap();
  Serial.printf(
      "[mem] %-22s free=%lu min=%lu maxBlock=%lu heapSize=%lu internalFree=%lu psramFree=%lu psramSize=%lu\n",
      stage,
      (unsigned long)freeHeap,
      (unsigned long)minFreeHeap,
      (unsigned long)ESP.getMaxAllocHeap(),
      (unsigned long)ESP.getHeapSize(),
      (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
      (unsigned long)ESP.getFreePsram(),
      (unsigned long)ESP.getPsramSize());
}

// Initialize KepecsWheel with wheel type 2 (DS3231)
// Use wheel type 1 for PCF8523
KepecsWheel wheel; // Default constructor uses type 2 (DS3231)
Hublink hublink(SD_CS);

int SLEEP_TIME_SECONDS = 10;
int SYNC_EVERY_MINUTES = 360; // 4 hours
int SYNC_FOR_SECONDS = 30;

void onTimestampReceived(uint32_t timestamp) {
  Serial.println("Received timestamp: " + String(timestamp));
  wheel.adjustRTC(timestamp);
}

void setup() {
  Serial.begin(115200);
  memUsbAtInit = usbConnectedAtInit();
  memWakeCount++;
  Serial.println("KepecsWheel Basic Example");

  if (memUsbAtInit) {
    Serial.printf("[mem] wake=%lu\n", (unsigned long)memWakeCount);
  }
  printMemoryStats("setup start");

  if (!wheel.begin()) {
    Serial.println("Failed to initialize KepecsWheel!");
    printMemoryStats("begin failed");
    while (1)
      delay(10);
  }
  printMemoryStats("after wheel.begin");

  Serial.println("KepecsWheel initialized successfully!");

  // log and increment log count
  wheel.logData();
  printMemoryStats("after logData");

  // loads vars from meta.json on hard reset
  if (wheel.reinit()) {
    beginHublink();
    printMemoryStats("after beginHublink");
  }

  // uses logCount to determine if it should sync
  if (wheel.shouldSync(SLEEP_TIME_SECONDS, SYNC_EVERY_MINUTES)) {
    hublink.setBatteryLevel((int)wheel.getBatteryPercent());
    hublink.sync(SYNC_FOR_SECONDS); // force sync
    printMemoryStats("after hublink.sync");
  }

  printMemoryStats("before sleep");
  if (memUsbAtInit) {
    if (memPreviousValid) {
      Serial.printf("[mem] previous wake before sleep: free=%lu min=%lu\n",
                    (unsigned long)memPreviousFreeHeap,
                    (unsigned long)memPreviousMinFreeHeap);
      Serial.printf("[mem] change at before sleep vs previous wake: free=%+ld min=%+ld\n",
                    (long)ESP.getFreeHeap() - (long)memPreviousFreeHeap,
                    (long)ESP.getMinFreeHeap() - (long)memPreviousMinFreeHeap);
    } else {
      Serial.println("[mem] no previous wake stored");
    }
  }
  memPreviousFreeHeap = ESP.getFreeHeap();
  memPreviousMinFreeHeap = ESP.getMinFreeHeap();
  memPreviousValid = true;

  // deep sleep
  wheel.sleep(SLEEP_TIME_SECONDS);
}

void loop() {
  if (wheel.logData()) {
    Serial.println("Data logged successfully");
  } else {
    Serial.println("Failed to log data");
  }

  // Sleep for 60 seconds
  wheel.sleep(60);
}

void beginHublink() {
  if (hublink.begin()) {
    Serial.println("✓ Hublink.");
    hublink.setTimestampCallback(onTimestampReceived);

    // override default values with values from meta.json
    if (hublink.hasMetaKey("wheel", "sleep_time_seconds")) {
      SLEEP_TIME_SECONDS = hublink.getMeta<int>("wheel", "sleep_time_seconds");
      Serial.println("SLEEP_TIME_SECONDS: " + String(SLEEP_TIME_SECONDS));
    }
    if (hublink.hasMetaKey("wheel", "sync_every_minutes")) {
      SYNC_EVERY_MINUTES = hublink.getMeta<int>("wheel", "sync_every_minutes");
      Serial.println("SYNC_EVERY_MINUTES: " + String(SYNC_EVERY_MINUTES));
    }
    if (hublink.hasMetaKey("wheel", "sync_for_seconds")) {
      SYNC_FOR_SECONDS = hublink.getMeta<int>("wheel", "sync_for_seconds");
      Serial.println("SYNC_FOR_SECONDS: " + String(SYNC_FOR_SECONDS));
    }
  } else {
    Serial.println("✗ Hublink Failed.");
  }
}