#pragma once

#include <stdint.h>

enum class PowerSourcePolicy : uint8_t {
  Unknown,
  External,
  Battery,
};

enum class IdlePolicyTarget : uint8_t {
  Active,
  Dimmed,
  ScreenOff,
  LightSleep,
  PowerOff,
};

constexpr uint32_t powerElapsedMs(uint32_t nowMs, uint32_t sinceMs) {
  return nowMs - sinceMs;
}

constexpr uint32_t powerAddSaturated(uint32_t value, uint32_t increment) {
  return value > UINT32_MAX - increment ? UINT32_MAX : value + increment;
}

struct NormalizedPowerTimeouts {
  uint32_t dimMs;
  uint32_t screenOffMs;
  uint32_t lightSleepMs;
  uint32_t powerOffMs;
};

constexpr NormalizedPowerTimeouts normalizePowerTimeouts(
    uint32_t dimMs, uint32_t screenOffMs, uint32_t lightSleepMs,
    uint32_t powerOffMs) {
  const uint32_t dim = dimMs < 1000U ? 1000U : dimMs;
  const uint32_t screenFloor = powerAddSaturated(dim, 1000U);
  const uint32_t screen =
      screenOffMs < screenFloor ? screenFloor : screenOffMs;
  const uint32_t sleepFloor = powerAddSaturated(screen, 1000U);
  const uint32_t sleep =
      lightSleepMs < sleepFloor ? sleepFloor : lightSleepMs;
  const uint32_t offFloor = powerAddSaturated(sleep, 1000U);
  const uint32_t off = powerOffMs < offFloor ? offFloor : powerOffMs;
  return {dim, screen, sleep, off};
}

constexpr IdlePolicyTarget selectIdlePolicyTarget(
    PowerSourcePolicy source, uint32_t bootAgeMs, uint32_t idleAgeMs,
    const NormalizedPowerTimeouts &timeouts, bool lightSleepSupported,
    uint32_t bootPowerOffGuardMs) {
  if (source != PowerSourcePolicy::Battery) {
    return IdlePolicyTarget::Active;
  }
  if (idleAgeMs >= timeouts.powerOffMs &&
      bootAgeMs >= bootPowerOffGuardMs) {
    return IdlePolicyTarget::PowerOff;
  }
  if (lightSleepSupported && idleAgeMs >= timeouts.lightSleepMs) {
    return IdlePolicyTarget::LightSleep;
  }
  if (idleAgeMs >= timeouts.screenOffMs) {
    return IdlePolicyTarget::ScreenOff;
  }
  return idleAgeMs >= timeouts.dimMs ? IdlePolicyTarget::Dimmed
                                     : IdlePolicyTarget::Active;
}

constexpr bool powerSourceDebounced(uint8_t sampleCount,
                                    uint8_t requiredSamples) {
  return requiredSamples > 0 && sampleCount >= requiredSamples;
}

constexpr NormalizedPowerTimeouts kPowerPolicyCheck =
    normalizePowerTimeouts(60000U, 120000U, 300000U, 600000U);
static_assert(selectIdlePolicyTarget(PowerSourcePolicy::External, UINT32_MAX,
                                    UINT32_MAX, kPowerPolicyCheck, true,
                                    600000U) == IdlePolicyTarget::Active,
              "external power must remain active");
static_assert(selectIdlePolicyTarget(PowerSourcePolicy::Battery, 600000U,
                                    300000U, kPowerPolicyCheck, true,
                                    600000U) == IdlePolicyTarget::LightSleep,
              "battery policy must retain light sleep");
static_assert(powerElapsedMs(0x100U, 0xFFFFFF00U) == 0x200U,
              "millis rollover must remain safe");
static_assert(powerSourceDebounced(3, 3),
              "three matching samples must establish source state");
