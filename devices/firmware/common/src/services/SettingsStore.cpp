#include "SettingsStore.h"

#include "Config.h"

void SettingsStore::init() {
  _brightness = DEFAULT_BRIGHTNESS;
  _volume = DEFAULT_VOLUME;
  _chatId = "";
  _useExternalSpeaker = false;
  _bleKeyboardEnabled = false;
  _inputMode = InputMode::Chat;
  _theme = ThemeId::Nerv;
  _externalSpeakerGain = kDefaultExternalGain;
  _voice = kDefaultVoice;
  _serverEndpointIndex = 0;
  _pendingFirmwareUpdate = false;
  _pendingFirmwareVersion = 0;
  _pendingFirmwareDownloadUrl = "";

  _ready = _prefs.begin(kNamespace, false);
  if (!_ready) {
    Serial.println("[Settings] Preferences init failed; using defaults");
    return;
  }

  _brightness =
      constrain(_prefs.getUChar(kBrightnessKey, DEFAULT_BRIGHTNESS), 0, 255);
  _volume = constrain(_prefs.getUChar(kVolumeKey, DEFAULT_VOLUME), 0, 255);
  _chatId = _prefs.getString(kChatIdKey, "");
  _useExternalSpeaker = _prefs.getBool(kExternalSpeakerKey, false);
  _bleKeyboardEnabled = _prefs.getBool(kBleKeyboardKey, false);
  const uint8_t storedInputMode = _prefs.getUChar(
      kInputModeKey, static_cast<uint8_t>(InputMode::Chat));
  _inputMode = inputModeFromStoredByte(storedInputMode);
  _theme = _prefs.getUChar(kThemeKey, static_cast<uint8_t>(ThemeId::Nerv)) ==
                   static_cast<uint8_t>(ThemeId::Plain)
               ? ThemeId::Plain
               : ThemeId::Nerv;
  _externalSpeakerGain = constrain(
      static_cast<int>(_prefs.getUChar(kExternalGainKey, kDefaultExternalGain)),
      kMinExternalGain, kMaxExternalGain);
  _voice = _prefs.getString(kVoiceKey, kDefaultVoice);
  _serverEndpointIndex =
      max(0, static_cast<int>(_prefs.getInt(kServerEndpointKey, 0)));
  _pendingFirmwareUpdate = _prefs.getBool(kFirmwarePendingKey, false);
  _pendingFirmwareVersion =
      max(0, static_cast<int>(_prefs.getInt(kFirmwareVersionKey, 0)));
  _pendingFirmwareDownloadUrl = _prefs.getString(kFirmwareUrlKey, "");
  if (_voice.isEmpty()) {
    _voice = kDefaultVoice;
  }
  if (_pendingFirmwareUpdate &&
      (_pendingFirmwareVersion <= FIRMWARE_VERSION ||
       _pendingFirmwareDownloadUrl.isEmpty())) {
    clearPendingFirmwareUpdate();
  }

  Serial.printf("[Settings] Loaded brightness=%d volume=%d chat=%s "
                "ext_spk=%d gain=%d voice=%s server=%d theme=%s mode=%u "
                "pending_fw=%d:%d\n",
                _brightness, _volume,
                _chatId.isEmpty() ? "(none)" : _chatId.c_str(),
                _useExternalSpeaker ? 1 : 0, _externalSpeakerGain,
                _voice.c_str(), _serverEndpointIndex,
                themeStyle(_theme).name, static_cast<unsigned>(_inputMode),
                _pendingFirmwareUpdate ? 1 : 0, _pendingFirmwareVersion);
}

void SettingsStore::setBrightness(int brightness) {
  _brightness = constrain(brightness, 0, 255);
  if (_ready) {
    _prefs.putUChar(kBrightnessKey, static_cast<uint8_t>(_brightness));
  }
}

void SettingsStore::setVolume(int volume) {
  _volume = constrain(volume, 0, 255);
  if (_ready) {
    _prefs.putUChar(kVolumeKey, static_cast<uint8_t>(_volume));
  }
}

void SettingsStore::setChatId(const String &chatId) {
  _chatId = chatId;
  if (_ready) {
    _prefs.putString(kChatIdKey, _chatId);
  }
}

void SettingsStore::clearChatId() {
  _chatId = "";
  if (_ready) {
    _prefs.remove(kChatIdKey);
  }
}

void SettingsStore::setUseExternalSpeaker(bool enabled) {
  _useExternalSpeaker = enabled;
  if (_ready) {
    _prefs.putBool(kExternalSpeakerKey, _useExternalSpeaker);
  }
}

void SettingsStore::setBleKeyboardEnabled(bool enabled) {
  _bleKeyboardEnabled = enabled;
  if (_ready) {
    _prefs.putBool(kBleKeyboardKey, _bleKeyboardEnabled);
  }
}

void SettingsStore::setInputMode(InputMode mode) {
  _inputMode = mode;
  if (_ready) {
    _prefs.putUChar(kInputModeKey, static_cast<uint8_t>(_inputMode));
  }
}

void SettingsStore::setTheme(ThemeId theme) {
  _theme = theme;
  if (_ready) {
    _prefs.putUChar(kThemeKey, static_cast<uint8_t>(_theme));
  }
}

void SettingsStore::setExternalSpeakerGain(int gain) {
  _externalSpeakerGain = constrain(gain, kMinExternalGain, kMaxExternalGain);
  if (_ready) {
    _prefs.putUChar(kExternalGainKey,
                    static_cast<uint8_t>(_externalSpeakerGain));
  }
}

void SettingsStore::setVoice(const String &voice) {
  _voice = voice.isEmpty() ? String(kDefaultVoice) : voice;
  if (_ready) {
    _prefs.putString(kVoiceKey, _voice);
  }
}

void SettingsStore::setServerEndpointIndex(int endpointIndex) {
  _serverEndpointIndex = max(0, endpointIndex);
  if (_ready) {
    _prefs.putInt(kServerEndpointKey, _serverEndpointIndex);
  }
}

void SettingsStore::setPendingFirmwareUpdate(int version,
                                             const String &downloadUrl) {
  if (version <= FIRMWARE_VERSION || downloadUrl.isEmpty()) {
    clearPendingFirmwareUpdate();
    return;
  }

  _pendingFirmwareUpdate = true;
  _pendingFirmwareVersion = version;
  _pendingFirmwareDownloadUrl = downloadUrl;
  if (_ready) {
    _prefs.putBool(kFirmwarePendingKey, true);
    _prefs.putInt(kFirmwareVersionKey, _pendingFirmwareVersion);
    _prefs.putString(kFirmwareUrlKey, _pendingFirmwareDownloadUrl);
  }
}

void SettingsStore::clearPendingFirmwareUpdate() {
  _pendingFirmwareUpdate = false;
  _pendingFirmwareVersion = 0;
  _pendingFirmwareDownloadUrl = "";
  if (_ready) {
    _prefs.remove(kFirmwarePendingKey);
    _prefs.remove(kFirmwareVersionKey);
    _prefs.remove(kFirmwareUrlKey);
  }
}

void SettingsStore::reset() {
  _brightness = DEFAULT_BRIGHTNESS;
  _volume = DEFAULT_VOLUME;
  _chatId = "";
  _useExternalSpeaker = false;
  _bleKeyboardEnabled = false;
  _inputMode = InputMode::Chat;
  _theme = ThemeId::Nerv;
  _externalSpeakerGain = kDefaultExternalGain;
  _voice = kDefaultVoice;
  _serverEndpointIndex = 0;
  _pendingFirmwareUpdate = false;
  _pendingFirmwareVersion = 0;
  _pendingFirmwareDownloadUrl = "";

  if (_ready) {
    _prefs.clear();
  }
}
