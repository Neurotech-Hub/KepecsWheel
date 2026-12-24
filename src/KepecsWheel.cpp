#include <stdio.h>
#include <math.h>
#include <SPI.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include "driver/gpio.h"
#include "KepecsWheel.h"

// Initialize static members
RTC_DATA_ATTR uint32_t KepecsWheel::_logCount = 0;
RTC_DATA_ATTR bool KepecsWheel::_lowBatteryHold = false;
RTC_DATA_ATTR bool KepecsWheel::_lowBatteryWarning = false;
uint8_t SD_CS = 10; // Default to 10, will be updated based on RTC type

// I2C address for RTCs
#define RTC_ADDRESS 0x68

// DS3231 temperature register
#define DS3231_TEMP_REG 0x11

KepecsWheel::KepecsWheel(uint8_t wheelType)
    : _pixel(1, PIN_NEOPIXEL, NEO_GRB + NEO_KHZ800)
{
    // Set RTC type based on wheel type
    _rtcType = (wheelType == 2) ? RTCType::DS3231 : RTCType::PCF8523;
    _isWakeFromSleep = false;
    _isRTCInitialized = false;
    _isSDInitialized = false;
    allInitialized = false;
    _isBatteryMonitorInitialized = false;
}

void KepecsWheel::updateSDCSPin()
{
    if (_rtcType == RTCType::DS3231)
    {
        _sdCSPin = A0; // DS3231 board uses A0 for SD_CS
        SD_CS = A0;    // Update global variable
    }
    else
    {
        _sdCSPin = 10; // PCF8523 board uses pin 10
        SD_CS = 10;    // Update global variable
    }
}

void KepecsWheel::enableI2CPower()
{
#ifdef I2C_POWER
    pinMode(I2C_POWER, OUTPUT);
    digitalWrite(I2C_POWER, HIGH);
    delay(10);
#endif
#ifdef PIN_I2C_POWER
    pinMode(PIN_I2C_POWER, OUTPUT);
    digitalWrite(PIN_I2C_POWER, HIGH);
    delay(10);
#endif
}

bool KepecsWheel::isValidBatteryVoltage(float voltage) const
{
    return !isnan(voltage) && voltage >= 2.0f && voltage <= 5.0f;
}

void KepecsWheel::wakeBatteryMonitor()
{
    if (!_isBatteryMonitorInitialized)
    {
        return;
    }
    _batteryMonitor.sleep(false);
    _batteryMonitor.wake();
}

bool KepecsWheel::beginBatteryMonitor()
{
    if (!_batteryMonitor.begin(&Wire))
    {
        Serial.println("  Battery: failed to begin()");
        _isBatteryMonitorInitialized = false;
        return false;
    }

    Serial.println("  Battery: begin() OK");
    _isBatteryMonitorInitialized = true;
    return sampleBattery();
}

bool KepecsWheel::sampleBattery()
{
    _batteryReadingValid = false;
    _lastBatteryVoltage = NAN;
    _lastBatteryPercent = NAN;

    if (!_isBatteryMonitorInitialized)
    {
        return false;
    }

    wakeBatteryMonitor();

    const uint8_t MAX_RETRIES = 10;
    for (uint8_t retries = 0; retries < MAX_RETRIES; retries++)
    {
        delay(1);
        float voltage = _batteryMonitor.cellVoltage();
        float percent = _batteryMonitor.cellPercent();
        Serial.printf("  Battery init - attempt %d: %.2fV\n", retries + 1, voltage);

        if (isValidBatteryVoltage(voltage))
        {
            _lastBatteryVoltage = voltage;
            if (!isnan(percent))
            {
                if (percent < 0.0f)
                {
                    percent = 0.0f;
                }
                if (percent > 100.0f)
                {
                    percent = 100.0f;
                }
                _lastBatteryPercent = percent;
            }
            _batteryReadingValid = true;
            return true;
        }
    }

    Serial.println("  Battery: no valid voltage reading");
    return false;
}

void KepecsWheel::evaluatePowerGate()
{
    if (!_batteryReadingValid)
    {
        // An unreadable gauge blocks storage for this wake, but does not latch
        // the low-battery warning or require recovery to 4.00 V.
        _powerSafeForStorage = false;
        _lowBatteryHold = _lowBatteryWarning;
        Serial.println("Power gate: unsafe (battery voltage unknown)");
        return;
    }

    if (_lowBatteryWarning || _lowBatteryHold)
    {
        if (_lastBatteryVoltage >= kBatteryRecoverVolts)
        {
            _lowBatteryHold = false;
            _lowBatteryWarning = false;
            _powerSafeForStorage = true;
            Serial.printf("Power gate: recovered (%.2fV >= %.2fV)\n",
                          _lastBatteryVoltage, kBatteryRecoverVolts);
        }
        else
        {
            if (_lastBatteryVoltage <= kBatteryTripVolts)
            {
                _lowBatteryWarning = true;
            }
            _lowBatteryHold = true;
            _powerSafeForStorage = false;
            Serial.printf("Power gate: hold (%.2fV < %.2fV recover)\n",
                          _lastBatteryVoltage, kBatteryRecoverVolts);
        }
        return;
    }

    if (_lastBatteryVoltage <= kBatteryTripVolts)
    {
        _lowBatteryHold = true;
        _lowBatteryWarning = true;
        _powerSafeForStorage = false;
        Serial.printf("Power gate: trip (%.2fV <= %.2fV)\n",
                      _lastBatteryVoltage, kBatteryTripVolts);
        return;
    }

    _powerSafeForStorage = true;
    Serial.printf("Power gate: safe (%.2fV)\n", _lastBatteryVoltage);
}

void KepecsWheel::unmountSD()
{
    if (_isSDInitialized)
    {
        SD.end();
        SPI.end();
        _isSDInitialized = false;
    }
}

bool KepecsWheel::begin()
{
    esp_sleep_wakeup_cause_t wakeup_reason = esp_sleep_get_wakeup_cause();
    esp_reset_reason_t reset_reason = esp_reset_reason();
    _isWakeFromSleep = (wakeup_reason == ESP_SLEEP_WAKEUP_TIMER);
    Serial.printf("Wakeup reason: %d\n", wakeup_reason);
    Serial.printf("Reset reason: %d\n", reset_reason);

    // Reset counter on hard reset, increment on timer wakeup
    if (!_isWakeFromSleep)
    {
        resetLogCount();
    }

    Serial.printf("Log count: %d\n", _logCount);
    pinMode(LED_BUILTIN, OUTPUT);
    enableNeoPixelPower();
    _pixel.begin();
    _pixel.setBrightness(80);
    _pixel.clear();
    _pixel.show();

    // Resolve CS before any later Hublink construction, even if SD stays unmounted.
    updateSDCSPin();

    // Set appropriate ULP sensor pin based on RTC type
    if (_rtcType == RTCType::DS3231)
    {
        _ulp.setSensorPin(GPIO_NUM_16); // v2 DS3231 board uses GPIO16/A2
    }
    else
    {
        _ulp.setSensorPin(GPIO_NUM_18); // v1 PCF8523 board uses GPIO18
    }

    enableI2CPower();
    Wire.begin();
    delay(10); // Give I2C time to stabilize

    // Sample the gauge before touching SD so a collapsing rail cannot brown out mid-write.
    beginBatteryMonitor();
    evaluatePowerGate();
    if (!_powerSafeForStorage)
    {
        _beginFailed = true;
        allInitialized = false;
        _isSDInitialized = false;
        _isRTCInitialized = false;
        Serial.println("Skipping SD/RTC init: power unsafe for storage");
        Serial.println("RTC time: unavailable (RTC not initialized)");
        return false;
    }

    // Now initialize SD with the correct CS pin
    SPI.begin(SCK, MISO, MOSI, _sdCSPin);
    if (SD.begin(_sdCSPin, SPI, 1000000))
    {
        Serial.println("SD Card initialized.");
        _isSDInitialized = true;
        _sdWriteOk = sdCardWritable();
        if (_sdWriteOk)
        {
            Serial.println("SD Card write check passed.");
        }
        else
        {
            Serial.println("SD Card write check failed.");
        }
    }
    else
    {
        Serial.println("SD Card initialization failed.");
        _isSDInitialized = false;
        _sdWriteOk = false;
    }

    // Initialize RTC based on type
    Serial.printf("  RTC: Initializing %s\n", (_rtcType == RTCType::DS3231) ? "DS3231" : "PCF8523");
    _isRTCInitialized = _rtc.begin(_rtcType);
    if (_isRTCInitialized)
    {
        DateTime rtcNow = _rtc.now();
        Serial.printf("RTC time: %04d-%02d-%02d %02d:%02d:%02d\n",
                      rtcNow.year(), rtcNow.month(), rtcNow.day(),
                      rtcNow.hour(), rtcNow.minute(), rtcNow.second());
    }
    else
    {
        Serial.println("RTC time: unavailable (RTC initialization failed)");
    }

    allInitialized = _isSDInitialized && _isRTCInitialized;
    _beginFailed = !allInitialized;
    if (!allInitialized)
    {
        Serial.print("Failure reason: ");
        if (!_isSDInitialized)
            Serial.println("SD Card");
        if (!_isRTCInitialized)
            Serial.println("RTC");
    }
    return allInitialized;
}

bool KepecsWheel::reinit()
{
    return _isWakeFromSleep || _beginFailed;
}

bool KepecsWheel::sdCardWritable()
{
    const char *probePath = "/.kepecs_write_test";
    if (SD.exists(probePath))
    {
        SD.remove(probePath);
    }

    File probe = SD.open(probePath, FILE_WRITE);
    if (!probe)
    {
        return false;
    }

    bool wrote = probe.println("ok") > 0;
    probe.close();
    SD.remove(probePath);
    return wrote;
}

bool KepecsWheel::readyToLog()
{
    bool ready = true;

    if (!_batteryReadingValid)
    {
        Serial.println("Go/no-go: failed voltage reading");
        ready = false;
    }
    else if (!_powerSafeForStorage)
    {
        Serial.printf("Go/no-go: low battery (%.2fV)\n", _lastBatteryVoltage);
        ready = false;
    }

    if (!_isSDInitialized)
    {
        Serial.println("Go/no-go: SD card not available");
        ready = false;
    }
    else if (!_sdWriteOk)
    {
        Serial.println("Go/no-go: SD card cannot be written");
        ready = false;
    }

    if (!_isRTCInitialized)
    {
        Serial.println("Go/no-go: RTC not available");
        ready = false;
    }
    else if (rtcNeedsSet())
    {
        Serial.println("Go/no-go: RTC time is not set");
        ready = false;
    }

    if (ready)
    {
        Serial.println("Go/no-go: passed");
    }
    return ready;
}

void KepecsWheel::enableNeoPixelPower()
{
#ifdef NEOPIXEL_POWER
    gpio_hold_dis((gpio_num_t)NEOPIXEL_POWER);
    pinMode(NEOPIXEL_POWER, OUTPUT);
    digitalWrite(NEOPIXEL_POWER, NEOPIXEL_POWER_ON);
    delay(10);
#endif
}

void KepecsWheel::pulseGoNoGo()
{
    enableNeoPixelPower();
    _pixel.setBrightness(80);
    _pixel.setPixelColor(0, _pixel.Color(255, 0, 0));
    _pixel.show();
    delay(400);
    _pixel.setPixelColor(0, _pixel.Color(0, 255, 0));
    _pixel.show();
    delay(400);
}

void KepecsWheel::haltGoNoGo()
{
    Serial.println("Go/no-go failed. Halting with red/green NeoPixel blink.");
    while (true)
    {
        pulseGoNoGo();
    }
}

bool KepecsWheel::rtcNeedsSet()
{
    if (!_isRTCInitialized)
    {
        return true;
    }
    if (_rtc.lostPower())
    {
        return true;
    }

    DateTime rtcNow = _rtc.now();
    return rtcNow.year() < 2020 || rtcNow.year() > 2099 ||
           rtcNow.month() < 1 || rtcNow.month() > 12 ||
           rtcNow.day() < 1 || rtcNow.day() > 31;
}

bool KepecsWheel::logData()
{
    if (!_powerSafeForStorage || !_isSDInitialized)
    {
        Serial.println("Power or SD not safe, skipping data logging");
        return false;
    }

    // Only log data if we woke from sleep
    if (!_isWakeFromSleep)
    {
        Serial.println("Not waking from sleep, skipping data logging");
        return false;
    }
    digitalWrite(LED_BUILTIN, HIGH);

    String currentFile = getCurrentFilename();

    // Check if file exists, create it with header if it doesn't
    if (!SD.exists(currentFile))
    {
        if (!createFile(currentFile))
        {
            digitalWrite(LED_BUILTIN, HIGH);
            delay(1000); // linger for a moment on error
            return false;
        }
    }

    // Open file in append mode
    File dataFile = SD.open(currentFile, FILE_APPEND);
    if (!dataFile)
    {
        Serial.println("Failed to open file for logging: " + currentFile);
        digitalWrite(LED_BUILTIN, HIGH);
        delay(1000); // linger for a moment on error
        return false;
    }

    DateTime now = _rtc.now();

    char datetime[20];
    snprintf(datetime, sizeof(datetime), "%04d-%02d-%02d %02d:%02d:%02d",
             now.year(), now.month(), now.day(),
             now.hour(), now.minute(), now.second());

    char voltageStr[8];
    float voltage = getBatteryVoltage();
    if (!isValidBatteryVoltage(voltage))
    {
        voltage = _lastBatteryVoltage;
    }
    snprintf(voltageStr, sizeof(voltageStr), "%.2f", voltage);

    String dataString = "";
    dataString = String(datetime) + "," + String(voltageStr) + "," + String((int)(_ulp.getEdgeCount() / 2));

    Serial.printf("\nLogging data: %s\n\n", dataString.c_str());

    // Write data
    bool success = dataFile.println(dataString);
    dataFile.close();
    incrementLogCount();
    digitalWrite(LED_BUILTIN, LOW);
    return success;
}

void KepecsWheel::showUsbWait()
{
    enableNeoPixelPower();
    _pixel.setBrightness(80);
    _pixel.setPixelColor(0, _pixel.Color(0, 0, 255));
    _pixel.show();
}

void KepecsWheel::endUsbWait()
{
    turnOffNeoPixel();
}

void KepecsWheel::turnOffNeoPixel()
{
    _pixel.clear();
    _pixel.show();
#ifdef NEOPIXEL_POWER
    gpio_hold_dis((gpio_num_t)NEOPIXEL_POWER);
    pinMode(NEOPIXEL_POWER, OUTPUT);
    digitalWrite(NEOPIXEL_POWER, !NEOPIXEL_POWER_ON);
    gpio_hold_en((gpio_num_t)NEOPIXEL_POWER);
    gpio_deep_sleep_hold_en();
#endif
}

void KepecsWheel::flashLowBatteryWarning()
{
    enableNeoPixelPower();
    _pixel.setBrightness(20);
    _pixel.setPixelColor(0, _pixel.Color(255, 0, 0));
    _pixel.show();
    delay(150);
    turnOffNeoPixel();
    Serial.println("Low-battery warning: red NeoPixel flash");
}

void KepecsWheel::sleepForPowerRetry()
{
    if (_lowBatteryWarning)
    {
        flashLowBatteryWarning();
        Serial.printf("Low-battery warning sleep: %d s (no SD/BLE)\n", kLowBatteryWarningSleepSeconds);
        sleep(kLowBatteryWarningSleepSeconds);
    }

    Serial.printf("Low-battery retry sleep: %d s (no SD/BLE)\n", kPowerRetrySleepSeconds);
    sleep(kPowerRetrySleepSeconds);
}

void KepecsWheel::blinkReady()
{
    enableNeoPixelPower();
    _pixel.setBrightness(80);
    Serial.println("Ready: 3 green NeoPixel blinks");

    for (int i = 0; i < 3; i++)
    {
        _pixel.setPixelColor(0, _pixel.Color(0, 255, 0));
        _pixel.show();
        delay(200);
        _pixel.clear();
        _pixel.show();
        delay(200);
    }

    turnOffNeoPixel();
}

void KepecsWheel::sleep(int seconds)
{
    digitalWrite(LED_BUILTIN, LOW);
    unmountSD();
    if (_isBatteryMonitorInitialized)
    {
        _batteryMonitor.enableSleep(true); // Enable sleep capability
        _batteryMonitor.sleep(true);       // Enter sleep mode
    }
    uint64_t microseconds = (uint64_t)seconds * 1000000ULL;
    esp_sleep_enable_timer_wakeup(microseconds);
    _ulp.clearEdgeCount();
    _ulp.begin();
    _ulp.start();
    esp_deep_sleep_start();
}

String KepecsWheel::getCurrentFilename()
{
    DateTime now = _rtc.now();
    char filename[20];
    snprintf(filename, sizeof(filename), "/WHEEL_%04d%02d%02d.csv",
             now.year(), now.month(), now.day());
    return String(filename);
}

bool KepecsWheel::createFile(String filename)
{
    // Ensure filename starts with a forward slash
    if (!filename.startsWith("/"))
    {
        filename = "/" + filename;
    }

    File file = SD.open(filename, FILE_WRITE);
    if (!file)
    {
        Serial.println("Failed to create file: " + filename);
        return false;
    }

    // Write header row
    if (file.println(CSV_HEADER))
    {
        Serial.println("Created new log file: " + filename);
        file.close();
        return true;
    }

    Serial.println("Failed to write header to file: " + filename);
    file.close();
    return false;
}

void KepecsWheel::adjustRTC(uint32_t timestamp)
{
    _rtc.adjustRTC(timestamp);
}

void KepecsWheel::resetLogCount()
{
    _logCount = 0;
}

void KepecsWheel::incrementLogCount()
{
    _logCount++;
}

uint32_t KepecsWheel::getLogCount()
{
    return _logCount;
}

bool KepecsWheel::shouldSync(int sleepSeconds, int syncMinutes)
{
    // Convert everything to minutes for comparison
    float elapsedMinutes = (float)(sleepSeconds * _logCount) / 60.0;
    Serial.printf("Sync check: elapsed=%.2f minutes, threshold=%d minutes\n", elapsedMinutes, syncMinutes);
    bool shouldSync = elapsedMinutes >= syncMinutes;
    if (shouldSync)
    {
        resetLogCount();
    }
    return shouldSync;
}

float KepecsWheel::getBatteryVoltage()
{
    if (!_isBatteryMonitorInitialized)
    {
        return _lastBatteryVoltage;
    }
    wakeBatteryMonitor();
    float voltage = _batteryMonitor.cellVoltage();
    if (isValidBatteryVoltage(voltage))
    {
        _lastBatteryVoltage = voltage;
        _batteryReadingValid = true;
        return voltage;
    }
    return _lastBatteryVoltage;
}

float KepecsWheel::getBatteryPercent()
{
    if (!_isBatteryMonitorInitialized)
    {
        return _lastBatteryPercent;
    }
    wakeBatteryMonitor();
    float percent = _batteryMonitor.cellPercent();
    if (isnan(percent))
    {
        return _lastBatteryPercent;
    }
    if (percent < 0.0f)
    {
        percent = 0.0f;
    }
    if (percent > 100.0f)
    {
        percent = 100.0f;
    }
    _lastBatteryPercent = percent;
    return percent;
}
