#include "Board.h"

#include "../Config.h"
#include "diag/Log.h"
#include <Wire.h>
#include <XPowersLib.h>
#include <driver/gpio.h>
#include <esp_sleep.h>

namespace {
/// QSPI bus used by the display panel.
Arduino_DataBus *displayBus =
    new Arduino_ESP32QSPI(LCD_CS_PIN, LCD_SCLK_PIN, LCD_SDIO0_PIN,
                          LCD_SDIO1_PIN, LCD_SDIO2_PIN, LCD_SDIO3_PIN);
/// Shared display panel instance.
Arduino_SH8601 *displayPanel = new Arduino_SH8601(
    displayBus, GFX_NOT_DEFINED, 0, SCREEN_WIDTH_PX, SCREEN_HEIGHT_PX);

/// Power-management IC driver instance.
XPowersPMU pmu;
/// Whether the PMU initialized successfully.
bool pmuReady = false;
/// Latched state of the PMU power button.
bool pwrPressed = false;
/// Timestamp until which a PMU button pulse remains visible.
unsigned long pwrPulseUntilMs = 0;
/// Timestamp of the last PMU IRQ poll.
unsigned long lastPmuPollMs = 0;
/// Touch state retained until release so one completed gesture can be emitted.
bool touchReady = false;
bool touchWasDown = false;
int touchStartX = 0;
int touchStartY = 0;
int touchLastX = 0;
int touchLastY = 0;
unsigned long lastTouchPollMs = 0;
TouchGesture pendingTouchGesture = TouchGesture::None;
/// Last brightness written to the display.
uint8_t currentBrightness = DEFAULT_BRIGHTNESS;
const DeviceCapabilities kCapabilities = {.externalSpeakerSwitch = false,
                                          .externalSpeakerGain = false,
                                          .lightSleep = true,
                                          .batteryLevel = true,
                                          .batteryVoltage = true,
                                          .usbPowerStatus = true,
                                          .endpointPreference = true,
                                          .bleKeyboard = true,
                                          .themeUi = true,
                                          .bootDisplay =
                                              SHOW_BOOT_LOG_ON_DISPLAY,
                                          .debugDisplay =
                                              SHOW_DEBUG_TEXT_ON_DISPLAY};

constexpr int magnitude(int value) { return value < 0 ? -value : value; }

constexpr TouchGesture classifyTouchGesture(int dx, int dy) {
  if (magnitude(dy) >= 40 && magnitude(dy) > magnitude(dx)) {
    return dy < 0 ? TouchGesture::SwipeUp : TouchGesture::SwipeDown;
  }
  return magnitude(dx) < 40 && magnitude(dy) < 40 ? TouchGesture::Tap
                                                   : TouchGesture::None;
}

static_assert(classifyTouchGesture(2, -60) == TouchGesture::SwipeUp);
static_assert(classifyTouchGesture(-3, 55) == TouchGesture::SwipeDown);
static_assert(classifyTouchGesture(5, 4) == TouchGesture::Tap);
static_assert(classifyTouchGesture(50, 5) == TouchGesture::None);

/**
 * @brief Enable PMU ADC channels used for power telemetry.
 */
void enablePmuAdc() {
  pmu.enableTemperatureMeasure();
  pmu.enableBattDetection();
  pmu.enableVbusVoltageMeasure();
  pmu.enableBattVoltageMeasure();
  pmu.enableSystemVoltageMeasure();
}

/**
 * @brief Poll PMU power-button IRQ state and update cached flags.
 */
void pollPmuButton() {
  if (!pmuReady || millis() - lastPmuPollMs < 20) {
    return;
  }
  const unsigned long now = millis();
  lastPmuPollMs = now;

  pmu.getIrqStatus();
  const bool negative = pmu.isPekeyNegativeIrq();
  const bool positive = pmu.isPekeyPositiveIrq();
  const bool shortPress = pmu.isPekeyShortPressIrq();
  const bool longPress = pmu.isPekeyLongPressIrq();

  if (negative) {
    pwrPressed = true;
    pwrPulseUntilMs = 0;
  }
  if (positive) {
    pwrPressed = false;
    pwrPulseUntilMs = 0;
  }
  if (shortPress) {
    if (negative || positive || pwrPressed) {
      pwrPressed = false;
      pwrPulseUntilMs = 0;
    } else {
      pwrPulseUntilMs = now + 180;
    }
  }
  if (longPress && !pwrPressed && !negative && !positive) {
    pwrPulseUntilMs = now + 1200;
  }
  pmu.clearIrqStatus();
}

bool readTouchPoint(int &x, int &y) {
  Wire.beginTransmission(TOUCH_I2C_ADDRESS);
  Wire.write(0x02);
  if (Wire.endTransmission() != 0 ||
      Wire.requestFrom(TOUCH_I2C_ADDRESS, static_cast<uint8_t>(5)) != 5) {
    return false;
  }

  const uint8_t points = Wire.read() & 0x0f;
  const uint8_t xHigh = Wire.read();
  const uint8_t xLow = Wire.read();
  const uint8_t yHigh = Wire.read();
  const uint8_t yLow = Wire.read();
  if (points == 0) {
    return false;
  }

  x = ((xHigh & 0x0f) << 8) | xLow;
  y = ((yHigh & 0x0f) << 8) | yLow;
  return true;
}

void pollTouch() {
  const unsigned long now = millis();
  if (!touchReady || now - lastTouchPollMs < 15) {
    return;
  }
  lastTouchPollMs = now;
  if (!touchWasDown && digitalRead(TOUCH_INT_PIN) == HIGH) {
    return;
  }

  int x = touchLastX;
  int y = touchLastY;
  const bool down = readTouchPoint(x, y);
  if (down) {
    if (!touchWasDown) {
      touchStartX = x;
      touchStartY = y;
    }
    touchLastX = x;
    touchLastY = y;
  } else if (touchWasDown && pendingTouchGesture == TouchGesture::None) {
    const int dx = touchLastX - touchStartX;
    const int dy = touchLastY - touchStartY;
    pendingTouchGesture = classifyTouchGesture(dx, dy);
  }
  touchWasDown = down;
}
} // namespace

namespace Board {
const DeviceCapabilities &capabilities() { return kCapabilities; }

/**
 * @brief Initialize board GPIO, I2C, PMU, and amplifier defaults.
 * @return True after initialization completes.
 */
bool init() {
  pinMode(BUTTON_A_PIN, INPUT_PULLUP);
  pinMode(AUDIO_PA_ENABLE_PIN, OUTPUT);
  digitalWrite(AUDIO_PA_ENABLE_PIN, HIGH);

  Wire.begin(BOARD_I2C_SDA_PIN, BOARD_I2C_SCL_PIN);
  Wire.setClock(400000);

  pinMode(TOUCH_INT_PIN, INPUT_PULLUP);
  Wire.beginTransmission(TOUCH_I2C_ADDRESS);
  touchReady = Wire.endTransmission() == 0;
  Log::client("Board", "FT3168 touch %s", touchReady ? "online" : "not found");

  pmuReady = pmu.begin(Wire, AXP2101_SLAVE_ADDRESS, BOARD_I2C_SDA_PIN,
                       BOARD_I2C_SCL_PIN);
  if (pmuReady) {
    pmu.disableIRQ(XPOWERS_AXP2101_ALL_IRQ);
    pmu.clearIrqStatus();
    pmu.setChargeTargetVoltage(3);
    pmu.enableIRQ(
        XPOWERS_AXP2101_PKEY_POSITIVE_IRQ | XPOWERS_AXP2101_PKEY_NEGATIVE_IRQ |
        XPOWERS_AXP2101_PKEY_SHORT_IRQ | XPOWERS_AXP2101_PKEY_LONG_IRQ);
    enablePmuAdc();
    Log::client("Board", "AXP2101 online batt=%dmV pct=%d vbus=%dmV",
                pmu.getBattVoltage(), pmu.getBatteryPercent(),
                pmu.getVbusVoltage());
  } else {
    Log::client("Board", "AXP2101 not found");
  }

  return true;
}

/**
 * @brief Service board-level background polling.
 */
void update() {
  pollPmuButton();
  pollTouch();
}

/**
 * @brief Access the shared display driver.
 * @return Reference to the display panel.
 */
Arduino_SH8601 &display() { return *displayPanel; }

/**
 * @brief Read the current state of button A.
 * @return True when button A is pressed.
 */
bool buttonAIsPressed() { return digitalRead(BUTTON_A_PIN) == LOW; }

/**
 * @brief Read the current state of the PMU-backed button B.
 * @return True when the button is pressed or within a pulse window.
 */
bool buttonBIsPressed() { return pwrPressed || millis() < pwrPulseUntilMs; }

TouchGesture consumeTouchGesture() {
  const TouchGesture gesture = pendingTouchGesture;
  pendingTouchGesture = TouchGesture::None;
  return gesture;
}

/**
 * @brief Apply display brightness and cache the requested value.
 * @param brightness Brightness level to apply.
 */
void setDisplayBrightness(uint8_t brightness) {
  currentBrightness = brightness;
  if (brightness == 0) {
    displayPanel->displayOff();
  } else {
    displayPanel->displayOn();
    displayPanel->setBrightness(brightness);
  }
}

/**
 * @brief Return the last requested display brightness.
 * @return Cached brightness level.
 */
uint8_t displayBrightness() { return currentBrightness; }

/**
 * @brief Enable or disable the external speaker amplifier.
 * @param enabled True to power the amplifier.
 */
void setAudioAmpEnabled(bool enabled) {
  digitalWrite(AUDIO_PA_ENABLE_PIN, enabled ? HIGH : LOW);
}

/**
 * @brief Report the battery charge percentage.
 * @return Battery percentage, or -1 if unavailable.
 */
int batteryLevel() {
  if (!pmuReady || !pmu.isBatteryConnect()) {
    return -1;
  }
  return pmu.getBatteryPercent();
}

/**
 * @brief Report the current battery voltage.
 * @return Battery voltage in millivolts, or 0 if unavailable.
 */
uint16_t batteryVoltageMv() {
  if (!pmuReady) {
    return 0;
  }
  return pmu.getBattVoltage();
}

/**
 * @brief Report the current USB VBUS voltage.
 * @return VBUS voltage in millivolts, or 0 if unavailable.
 */
uint16_t vbusVoltageMv() {
  if (!pmuReady) {
    return 0;
  }
  return pmu.getVbusVoltage();
}

/**
 * @brief Determine whether USB power is present.
 * @return True when VBUS is detected.
 */
bool usbConnected() { return pmuReady && pmu.isVbusIn(); }

/**
 * @brief Return a short label for the current power source.
 * @return "USB", "BAT", or "?" when unknown.
 */
const char *powerSourceLabel() {
  if (!pmuReady) {
    return "?";
  }
  if (usbConnected()) {
    return "USB";
  }
  if (pmu.isBatteryConnect()) {
    return "BAT";
  }
  return "?";
}

/**
 * @brief Enter one light-sleep interval and report why the device woke.
 * @param wakeIntervalMs Timer wake interval in milliseconds.
 * @return Wake reason used by shared power management.
 */
LightSleepWakeReason enterLightSleep(unsigned long wakeIntervalMs) {
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  gpio_wakeup_enable(BUTTON_A_PIN, GPIO_INTR_LOW_LEVEL);
  if (BUTTON_B_PIN != GPIO_NUM_NC) {
    gpio_wakeup_enable(BUTTON_B_PIN, GPIO_INTR_LOW_LEVEL);
  }
  gpio_wakeup_enable(static_cast<gpio_num_t>(TOUCH_INT_PIN),
                     GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup(wakeIntervalMs * 1000ULL);

  esp_light_sleep_start();

  const esp_sleep_wakeup_cause_t reason = esp_sleep_get_wakeup_cause();
  update();
  if (reason == ESP_SLEEP_WAKEUP_GPIO) {
    return LightSleepWakeReason::Button;
  }
  if (reason == ESP_SLEEP_WAKEUP_TIMER) {
    return buttonAIsPressed() || buttonBIsPressed() ? LightSleepWakeReason::Button
                                                    : LightSleepWakeReason::Timer;
  }
  return LightSleepWakeReason::Other;
}

/**
 * @brief Report why this boot resumed from deep sleep.
 * @return Deep sleep wake reason used by the shared controller.
 */
DeepSleepWakeReason deepSleepWakeReason() {
  const esp_sleep_wakeup_cause_t reason = esp_sleep_get_wakeup_cause();
  if (reason == ESP_SLEEP_WAKEUP_TIMER) {
    return DeepSleepWakeReason::Timer;
  }
  if (reason == ESP_SLEEP_WAKEUP_EXT1 || reason == ESP_SLEEP_WAKEUP_GPIO) {
    return DeepSleepWakeReason::Button;
  }
  if (reason == ESP_SLEEP_WAKEUP_UNDEFINED) {
    return DeepSleepWakeReason::None;
  }
  return DeepSleepWakeReason::Other;
}

/**
 * @brief Enter deep sleep until the timer or wake-capable button fires.
 * @param sleepUs Timer wake interval in microseconds.
 */
void enterDeepSleep(uint64_t sleepUs) {
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_timer_wakeup(sleepUs);
  if (BUTTON_A_PIN != GPIO_NUM_NC) {
    esp_sleep_enable_ext1_wakeup(1ULL << static_cast<unsigned>(BUTTON_A_PIN),
                                 ESP_EXT1_WAKEUP_ANY_LOW);
  }
  esp_deep_sleep_start();
}

/**
 * @brief Shut down display and audio, then enter deep sleep.
 */
void powerOff() {
  setAudioAmpEnabled(false);
  setDisplayBrightness(BRIGHTNESS_OFF);

  if (pmuReady) {
    pmu.shutdown();
    delay(200);
  }
  esp_deep_sleep_start();
}
} // namespace Board
