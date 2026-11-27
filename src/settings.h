// trials_hd - application settings owner and registry helpers.

#pragma once

#include <cstdlib>
#include <string>
#include <string_view>

#include <rex/platform.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>

namespace trials_hd {

class TrialsHdSettings final : public rex::SettingOwner {
 public:
  TrialsHdSettings() : SettingOwner("trials") {}

  REX_SETTING(bool, fps_unlock, true,
              "Remove the game's 60 Hz swap/frame cap while keeping fixed 60 Hz physics",
              rex::kRestart);
  REX_SETTING(bool, log_simulation_rate, false,
              "Log simulation tick step timing and interpolation weights for the first few frames");
  REX_SETTING(bool, show_performance_overlay, false,
              "Show the FPS counter overlay in the top-left corner");
  REX_SETTING(std::string, install_game, "",
              "Install the game from this package or folder, then start it", rex::kNoSave);
  REX_SETTING(std::string, install_dlc, "",
              "Install DLC from this package or folder into the installed game, then start it",
              rex::kNoSave);
};

inline TrialsHdSettings& GetTrialsSettings() {
  static TrialsHdSettings instance;
  return instance;
}

inline rex::ISettingsRegistry*& SettingsRegistrySlot() {
  static rex::ISettingsRegistry* registry = nullptr;
  return registry;
}

inline void SetSettingsRegistry(rex::ISettingsRegistry* registry) {
  SettingsRegistrySlot() = registry;
}

inline rex::ISettingsRegistry* GetSettingsRegistry() {
  return SettingsRegistrySlot();
}

inline std::string GetSettingText(std::string_view name, std::string_view fallback = {}) {
  rex::ISettingsRegistry* registry = GetSettingsRegistry();
  if (!registry) {
    return std::string(fallback);
  }
  auto found = registry->Find(name);
  if (!found || !*found) {
    return std::string(fallback);
  }
  return (*found)->GetText();
}

inline bool GetSettingBool(std::string_view name, bool fallback = false) {
  const std::string text = GetSettingText(name);
  if (text.empty()) {
    return fallback;
  }
  return text == "true" || text == "1";
}

inline int GetSettingInt(std::string_view name, int fallback = 0) {
  const std::string text = GetSettingText(name);
  if (text.empty()) {
    return fallback;
  }
  try {
    return std::stoi(text);
  } catch (...) {
    return fallback;
  }
}

inline bool IsSettingDefault(std::string_view name) {
  rex::ISettingsRegistry* registry = GetSettingsRegistry();
  if (!registry) {
    return true;
  }
  auto found = registry->Find(name);
  if (!found || !*found) {
    return true;
  }
  return (*found)->GetLayer() == rex::SettingLayer::kDefault;
}

inline bool SetSettingText(std::string_view name, std::string_view value) {
  rex::ISettingsRegistry* registry = GetSettingsRegistry();
  if (!registry) {
    return false;
  }
  return static_cast<bool>(registry->SetText(name, value));
}

inline void RegisterTrialsAliases(rex::ISettingsRegistry& settings) {
  settings.AddAlias("fps_unlock", "trials.fps_unlock");
  settings.AddAlias("log_simulation_rate", "trials.log_simulation_rate");
  settings.AddAlias("show_performance_overlay", "trials.show_performance_overlay");
  settings.AddAlias("install_game", "trials.install_game");
  settings.AddAlias("install_dlc", "trials.install_dlc");
  settings.AddAlias("game_data_root", "title.game_root");
  settings.AddAlias("display_width", "ui.window_width");
  settings.AddAlias("display_height", "ui.window_height");
  settings.AddAlias("host_vsync", "gpu.vsync");
  settings.AddAlias("vulkan_device", "gpu.vulkan.device");
  settings.AddAlias("draw_resolution_scale_x", "gpu.resolution_scale_x");
  settings.AddAlias("draw_resolution_scale_y", "gpu.resolution_scale_y");
}

}  // namespace trials_hd
