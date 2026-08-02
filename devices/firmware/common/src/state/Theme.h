#pragma once

#include <stdint.h>

enum class ThemeId : uint8_t {
  Plain,
  Nerv,
};

enum class UiSeverity : uint8_t {
  Normal,
  Info,
  Success,
  Warning,
  Error,
};

struct ThemePalette {
  uint16_t background;
  uint16_t primary;
  uint16_t secondary;
  uint16_t muted;
  uint16_t info;
  uint16_t success;
  uint16_t warning;
  uint16_t error;
};

struct ThemeStyle {
  ThemeId id;
  const char *name;
  ThemePalette palette;
  bool decorated;
};

inline const ThemeStyle &themeStyle(ThemeId id) {
  static const ThemeStyle plain = {
      ThemeId::Plain,
      "Plain",
      {0x0000, 0xFFFF, 0xBDF7, 0x7BEF, 0x07FF, 0x07E0, 0xFFE0, 0xF800},
      false,
  };
  static const ThemeStyle nerv = {
      ThemeId::Nerv,
      "NERV",
      {0x0000, 0xFFDF, 0xF982, 0x52AA, 0x06DB, 0x06DB, 0xFFE0, 0xF800},
      true,
  };
  return id == ThemeId::Nerv ? nerv : plain;
}

constexpr ThemeId nextTheme(ThemeId id) {
  return id == ThemeId::Plain ? ThemeId::Nerv : ThemeId::Plain;
}

inline uint16_t themeColorForSeverity(const ThemeStyle &theme,
                                      UiSeverity severity) {
  switch (severity) {
  case UiSeverity::Info:
    return theme.palette.info;
  case UiSeverity::Success:
    return theme.palette.success;
  case UiSeverity::Warning:
    return theme.palette.warning;
  case UiSeverity::Error:
    return theme.palette.error;
  case UiSeverity::Normal:
  default:
    return theme.palette.primary;
  }
}

static_assert(nextTheme(nextTheme(ThemeId::Plain)) == ThemeId::Plain,
              "theme cycling must be stable");
