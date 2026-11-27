// trials_hd - Application lifecycle, hooks coordination, and UI shell.

#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include <rex/app/title_app.h>
#include <rex/hid/input_system.h>
#include <rex/kernel/title_paths.h>
#include <rex/kernel/title_runtime.h>
#include <rex/logging/log_category.h>
#include <rex/path_settings.h>
#include <rex/platform/file.h>
#include <rex/result.h>
#include <rex/settings_registry.h>
#include <rex/title.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/ui_system.h>
#include <rex/utility.h>
#include <rex/xam/achievement_manager.h>

#include "ui/overlay/achievement_overlay.h"

#include "achievements_controls.h"
#include "generated/default/trials_hd_init.h"
#include "graphics_settings.h"
#include "installer/game_installer.h"
#include "installer/installer_dialog.h"
#include "keyboard_controls.h"
#include "package_license.h"
#include "performance_overlay.h"
#include "settings.h"
#include "ui_theme.h"
#include "virtual_pad.h"

#if defined(__EMSCRIPTEN__)
#include "web/web_files.h"
#include "web/web_input.h"
#include <rex/input/web/web_input_driver.h>
#endif

namespace trials_hd {

class TrialsHdApp final : public rex::app::TitleApp, public rex::ui::IUIEventListener {
 public:
  TrialsHdApp() : rex::app::TitleApp("trials_hd", kPPCImageConfig) { s_instance_ = this; }

  ~TrialsHdApp() override {
    if (s_instance_ == this) {
      s_instance_ = nullptr;
    }
  }

  static TrialsHdApp* Instance() { return s_instance_; }

  bool IsInstallerOpen() const { return installer_.load() != nullptr; }

  // Game-menu hooks run on guest threads. Only create ImGui dialogs on the UI
  // thread, and don't toggle an already-open menu if a held button repeats.
  void ShowGraphicsSettings() {
    if (auto* ui = FindUI()) {
      ui->PostTask([this] {
        if (!graphics_settings_.load()) {
          ToggleGraphicsSettings();
        }
      });
    }
  }

  void ShowAchievements() {
    if (auto* ui = FindUI()) {
      ui->PostTask([this] { GetUI().ShowOverlay("achievements", true); });
    }
  }

  void RequestQuit() {
    rex::app::RequestShutdown(0);
  }

  rex::Result<void> OnConfigure(rex::SettingsRegistry& settings) override {
    trials_hd::SetSettingsRegistry(&settings);
    trials_hd::RegisterTrialsAliases(settings);
    REX_TRY_VOID(settings.Register(trials_hd::GetTrialsSettings()));

    auto set_default = [&](std::string_view name, std::string_view value) {
      (void)settings.SetText(rex::SettingLayer::kTitle, name, value);
    };

#if defined(__EMSCRIPTEN__)
    set_default("gpu.driver", "webgpu");
    const auto web_root = trials_hd::web::PersistentDataRoot();
    if (!web_root.empty()) {
      set_default("app.user_root", web_root.string());
      set_default("app.cache_root", (web_root / "cache").string());
    }
#else
    set_default("gpu.driver", "vulkan");
    set_default("app.user_root", "{app.root}");
    set_default("app.cache_root", "{app.root}/cache");
#endif
    set_default("ui.title", "Trials HD");

    // Trials HD renders purely through standard Xenos EDRAM draws + shader
    // constants, never using GPU memexport or host-visible EDRAM writeback.
    set_default("gpu.xenos.readback_memexport", "false");
    set_default("gpu.xenos.clear_memory_page_state", "false");
    // Batch each frame's PM4 buffers into a single GPU submit per XE_SWAP.
    set_default("gpu.vulkan.submit_on_primary_buffer_end", "false");
    // Fast readback handles Trials HD's small CPU UI/thumbnail resolves while
    // keeping full scene resolves GPU-only.
    set_default("gpu.xenos.readback_resolve", "fast");
    set_default("gpu.xenos.readback_resolve_max_bytes", "65536");

    trials_hd::ApplyKeyboardDefaults();
    return rex::Ok();
  }

  rex::Result<void> OnInit() override {
    auto& settings = REX_SETTINGS();
    auto& ui = GetUI();

    trials_hd::ApplyUiTheme(ui.GetImGuiStyle(), ui.GetStyle());
    trials_hd::ApplyStartupGraphicsSettings();
    trials_hd::ApplyDisplayMode();

    const bool unlocked = trials_hd::GetTrialsSettings().fps_unlock.Get();
    (void)settings.SetText(rex::SettingLayer::kTitle,
                           "gpu.xenos.present_fps_limit_guest_paced",
                           unlocked ? "true" : "false");
    if (!unlocked && trials_hd::IsSettingDefault("gpu.xenos.present_fps_limit")) {
      (void)settings.SetText(rex::SettingLayer::kTitle, "gpu.xenos.present_fps_limit", "60");
    }

    REXLOG_INFO("fps_unlock = {}, gpu.resolution_scale_x = {}",
                unlocked ? "true" : "false",
                trials_hd::GetSettingText("gpu.resolution_scale_x", "1"));
    REXLOG_INFO("gpu.xenos.readback_memexport = {}",
                trials_hd::GetSettingText("gpu.xenos.readback_memexport"));
    REXLOG_INFO("gpu.xenos.clear_memory_page_state = {}",
                trials_hd::GetSettingText("gpu.xenos.clear_memory_page_state"));
    REXLOG_INFO("gpu.vulkan.submit_on_primary_buffer_end = {}",
                trials_hd::GetSettingText("gpu.vulkan.submit_on_primary_buffer_end"));
    REXLOG_INFO("gpu.xenos.readback_resolve = {} (max {} bytes)",
                trials_hd::GetSettingText("gpu.xenos.readback_resolve"),
                trials_hd::GetSettingText("gpu.xenos.readback_resolve_max_bytes"));

    if (auto ach = ui.GetOverlay("achievements"); ach && *ach) {
      if (auto* overlay = dynamic_cast<rex::ui::AchievementsOverlayDialog*>(*ach)) {
        overlay->SetScrollInputProvider(
            [controls = trials_hd::AchievementControls{}]() mutable {
              return controls.Poll();
            });
      }
    }

    event_listener_guard_ = ui.AddEventListener(*this);
    trials_hd::SyncPerformanceOverlay(ui);

    MigrateLegacyUserFolder();

#if !defined(__EMSCRIPTEN__)
    const std::string configured_root = trials_hd::GetSettingText("title.game_root");
    const std::filesystem::path install_dir = configured_root.empty()
        ? ResolveAssetsDir() : std::filesystem::path(configured_root);
    std::vector<std::filesystem::path> cli_paths;
    const bool reinstall_game = !trials_hd::GetTrialsSettings().install_game.Get().empty();
    for (std::string_view key : {"trials.install_game", "trials.install_dlc"}) {
      std::string value = trials_hd::GetSettingText(key);
      if (!value.empty()) {
        cli_paths.emplace_back(value);
        (void)settings.SetText(rex::SettingLayer::kRuntime, key, "");
      }
    }

    const bool game_root_default = trials_hd::IsSettingDefault("title.game_root");
    const bool needs_install =
        !cli_paths.empty() || !trials_hd::installer::IsGameInstalled(install_dir);

    if (needs_install && !ui.IsHeadless()) {
      trials_hd::InstallerDialog::Options options;
      options.install_dir = install_dir;
      options.initial_paths = std::move(cli_paths);
      options.auto_install = !options.initial_paths.empty();
      options.reinstall_game = reinstall_game;
      options.in_game = false;
      OpenSetupInstaller(std::move(options));
    } else if (game_root_default && trials_hd::installer::IsGameInstalled(install_dir)) {
      (void)settings.SetText(rex::SettingLayer::kTitle, "title.game_root", install_dir.string());
    }
#endif
    return rex::Ok();
  }

  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    const std::filesystem::path root = title.GetTitlePaths().game_root.Get();
    game_data_root_ = root;
    trials_hd::ApplyPackageLicense(root);
    RegisterDefaultAchievements(title.GetAchievementManager());

#if !defined(__EMSCRIPTEN__)
    StartVirtualPad();
#endif
    StartGuideWatcher();

    REXLOG_INFO("Trials HD started");
    return rex::Ok();
  }

  void OnShutdown() override {
    stopping_.store(true);
    guide_stop_.store(true);
    if (guide_thread_.joinable()) {
      guide_thread_.join();
    }
    if (auto* dialog = graphics_settings_.load()) {
      dialog->RequestClose();
    }
    trials_hd::ShutdownPerformanceOverlay();
    event_listener_guard_ = {};
    SetDialogInputBlocked(false);
    hold_input_until_released_.store(false);
    rex::app::TitleApp::OnShutdown();
  }

  void OnRelease() override {
    trials_hd::SetSettingsRegistry(nullptr);
    rex::app::TitleApp::OnRelease();
  }

  void OnUIEvent(const rex::ui::UIEvent& event) override {
    if (const auto* drop = event.As<rex::ui::FileDropEvent>()) {
      if (auto* dlg = installer_.load()) {
        dlg->AddPath(drop->GetFilename());
      }
    }
  }

  void OnInputEvent(rex::InputEvent& event) override {
    if (event.type != rex::InputEvent::Type::kKeyDown || event.repeat) {
      return;
    }
    if (event.key == rex::VirtualKey::kF1) {
      ToggleGraphicsSettings();
      event.handled = true;
    } else if (event.key == rex::VirtualKey::kF2) {
      trials_hd::TogglePerformanceOverlay(GetUI());
      event.handled = true;
    }
  }

 private:
  static std::filesystem::path ResolveAssetsDir() {
    std::error_code ec;
    const auto exe_assets = rex::platform::GetExecutableFolder() / "assets";
    if (std::filesystem::is_directory(exe_assets, ec)) {
      return exe_assets;
    }
    const auto cwd_assets = std::filesystem::current_path(ec) / "assets";
    if (std::filesystem::is_directory(cwd_assets, ec)) {
      return cwd_assets;
    }
    return trials_hd::installer::DefaultInstallDir();
  }

  static void MigrateLegacyUserFolder() {
#if !defined(__EMSCRIPTEN__)
    std::filesystem::path base_dir = REX_PATHS().config_file.Get().parent_path();
    if (base_dir.empty()) {
      base_dir = rex::platform::GetExecutableFolder();
    }
    const std::filesystem::path legacy_dir = rex::platform::GetUserFolder() / "trials_hd";
    if (std::filesystem::exists(legacy_dir) && legacy_dir != base_dir) {
      std::error_code ec;
      for (const auto& entry : std::filesystem::directory_iterator(legacy_dir, ec)) {
        const auto dst = base_dir / entry.path().filename();
        if (!std::filesystem::exists(dst, ec)) {
          std::filesystem::copy(entry.path(), dst,
                                std::filesystem::copy_options::recursive, ec);
          REXLOG_INFO("Migrated legacy {} -> {}", entry.path().string(), dst.string());
        }
      }
    }
#endif
  }

  void SetDialogInputBlocked(bool blocked) {
    if (blocked && !ui_block_held_) {
      GetInput().AcquireUIBlock();
      ui_block_held_ = true;
    } else if (!blocked && ui_block_held_) {
      GetInput().ReleaseUIBlock();
      ui_block_held_ = false;
    }
  }

  void OpenSetupInstaller(trials_hd::InstallerDialog::Options options) {
    auto dialog = std::make_unique<trials_hd::InstallerDialog>(
        GetUI(), std::move(options),
        [this](const std::filesystem::path& assets_dir) {
          installer_ = nullptr;
          if (stopping_.load()) {
            return;
          }
          hold_input_until_released_.store(true);
          if (GetInput().IsAnyButtonDown() || GetInput().IsAnyKeyDown()) {
            SetDialogInputBlocked(true);
          } else {
            hold_input_until_released_.store(false);
            SetDialogInputBlocked(false);
          }
          (void)REX_SETTINGS().SetText(rex::SettingLayer::kTitle, "title.game_root",
                                       assets_dir.string());
        },
        [this] {
          installer_ = nullptr;
          if (stopping_.load()) {
            return;
          }
          SetDialogInputBlocked(false);
          rex::app::RequestShutdown(0);
        });
    installer_ = dialog.get();
    SetDialogInputBlocked(true);
    GetUI().AddDialog(std::move(dialog));
  }

  void ToggleGraphicsSettings() {
#if !defined(__EMSCRIPTEN__)
    if (installer_.load()) {
      return;  // The setup screen has the controller until the game starts.
    }
#endif
    if (auto* dialog = graphics_settings_.load()) {
      dialog->RequestClose();
      return;
    }
    auto config_path = REX_PATHS().config_file.Get();
    if (config_path.empty()) {
      config_path = rex::platform::GetExecutableFolder() / "trials_hd.toml";
    }
    trials_hd::GraphicsSettingsDialog::GameTab game_tab;
#if !defined(__EMSCRIPTEN__)
    if (!game_data_root_.empty()) {
      game_tab.installed_dlc = trials_hd::installer::InstalledDlcNames(game_data_root_);
      game_tab.installed_tracks = trials_hd::installer::InstalledTrackCount(game_data_root_);
      game_tab.on_add_dlc = [this] {
        if (auto* ui = FindUI()) {
          ui->PostTask([this] { OpenDlcInstaller(); });
        }
      };
    }
#endif
    auto dialog = std::make_unique<trials_hd::GraphicsSettingsDialog>(
        GetUI(), std::move(config_path),
        [this] {
          graphics_settings_ = nullptr;
          if (stopping_.load()) {
            return;
          }
          hold_input_until_released_.store(true);
          if (!GetInput().IsAnyButtonDown() && !GetInput().IsAnyKeyDown()) {
            hold_input_until_released_.store(false);
            SetDialogInputBlocked(false);
          }
        },
        std::move(game_tab));
    graphics_settings_ = dialog.get();
    SetDialogInputBlocked(true);
    GetUI().AddDialog(std::move(dialog));
  }

#if !defined(__EMSCRIPTEN__)
  void OpenDlcInstaller() {
    if (installer_.load() || !FindUI()) {
      return;
    }
    if (auto* dialog = graphics_settings_.load()) {
      dialog->RequestClose();
    }
    trials_hd::InstallerDialog::Options options;
    options.install_dir = game_data_root_;
    options.in_game = true;
    auto dialog = std::make_unique<trials_hd::InstallerDialog>(
        GetUI(), std::move(options),
        [](const std::filesystem::path&) {},
        [this] {
          installer_ = nullptr;
          hold_input_until_released_.store(true);
          if (!GetInput().IsAnyButtonDown() && !GetInput().IsAnyKeyDown()) {
            hold_input_until_released_.store(false);
            SetDialogInputBlocked(false);
          }
        });
    installer_ = dialog.get();
    SetDialogInputBlocked(true);
    GetUI().AddDialog(std::move(dialog));
  }

  void StartVirtualPad() {
    if (virtual_pad_started_.exchange(true)) {
      return;
    }
    trials_hd::StartVirtualPadFromEnvironment([this](const std::string& path) {
      if (auto* ui = FindUI()) {
        ui->PostTask([this, path] { CaptureGuestFrame(path); });
      }
    });
  }

  void CaptureGuestFrame(const std::string& path) {
    REXLOG_WARN("CaptureGuestFrame({}) is unavailable with the current SDK graphics interface",
                path);
  }
#endif

  // Opens settings with Guide or Back + Start on a controller, and drains
  // held buttons/keys on dialog close before unblocking title input.
  void StartGuideWatcher() {
    if (guide_started_.exchange(true)) {
      return;
    }
    guide_stop_.store(false);
#if !defined(__EMSCRIPTEN__)
    guide_thread_ = std::thread([this] {
      bool was_down = false;
      while (!guide_stop_.load()) {
        bool shortcut = false;
        int count = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
          for (int i = 0; i < count; ++i) {
            SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
            if (!pad) {
              continue;
            }
            shortcut = shortcut || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_GUIDE) ||
                       (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK) &&
                        SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START));
          }
          SDL_free(ids);
        }
        if (shortcut && !was_down) {
          if (auto* ui = FindUI()) {
            ui->PostTask([this] { ToggleGraphicsSettings(); });
          }
        }
        was_down = shortcut;

        if (hold_input_until_released_.load() && !graphics_settings_.load() &&
            !installer_.load()) {
          if (!GetInput().IsAnyButtonDown() && !GetInput().IsAnyKeyDown()) {
            hold_input_until_released_.store(false);
            if (auto* ui = FindUI()) {
              ui->PostTask([this] {
                if (!graphics_settings_.load() && !installer_.load() &&
                    !hold_input_until_released_.load()) {
                  SetDialogInputBlocked(false);
                }
              });
            }
          }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
      }
    });
#endif
  }

  static void RegisterDefaultAchievements(rex::xam::IAchievementManager& manager) {
    if (!manager.ListAchievements().empty()) {
      return;
    }
    static const rex::Achievement kDefaults[] = {
        {4, "The Challenger", "Unlock the first tournament.",
         "Unlock the first tournament.", "ach_001.png", 4, 10, 0},
        {5, "Leave Nothing in One Piece",
         "Completely destroy the bike and break all the bones of your rider in a single crash.",
         "Completely destroy the bike and break all the bones of your rider in a single crash.",
         "ach_002.png", 5, 5, 0},
        {6, "The Creator", "Create a custom track and save it.",
         "Create a custom track and save it.", "ach_003.png", 6, 5, 0},
        {7, "Bling", "Get at least 5 Gold Medals.", "Get at least 5 Gold Medals.",
         "ach_004.png", 7, 15, 0},
        {8, "Full Throttle",
         "Complete the track 'Container Rush' without releasing the throttle.",
         "Complete the track 'Container Rush' without releasing the throttle.",
         "ach_005.png", 8, 15, 0},
        {9, "Market Meltdown",
         "Skyrocket all the crates in 'Stock Market' skill game.",
         "Skyrocket all the crates in 'Stock Market' skill game.", "ach_006.png", 9, 15, 0},
        {10, "Strike!", "Get a strike in the 'Midnight Bowling' skill game.",
         "Get a strike in the 'Midnight Bowling' skill game.", "ach_007.png", 10, 15, 0},
        {11, "Trials Master", "Unlock all tracks in the game.",
         "Unlock all tracks in the game.", "ach_008.png", 11, 15, 0},
        {12, "Unyielding",
         "Complete the track 'Groundhog Returns' without changing the posture of the rider.",
         "Complete the track 'Groundhog Returns' without changing the posture of the rider.",
         "ach_009.png", 12, 15, 0},
        {13, "Life is Harsh", "Complete all Hard tracks.", "Complete all Hard tracks.",
         "ach_010.png", 13, 20, 0},
        {14, "Demon on Wheels", "Complete all Extreme tracks.",
         "Complete all Extreme tracks.", "ach_011.png", 14, 30, 0},
        {15, "Marathon",
         "Complete the 'Ultimate Endurance' tournament without a single fault.",
         "Complete the 'Ultimate Endurance' tournament without a single fault.",
         "ach_000.png", 15, 40, 0},
    };
    (void)manager.RegisterAchievements(kDefaults);
  }

  inline static TrialsHdApp* s_instance_{nullptr};
  std::filesystem::path game_data_root_;
  std::atomic<trials_hd::GraphicsSettingsDialog*> graphics_settings_{nullptr};
  std::atomic<trials_hd::InstallerDialog*> installer_{nullptr};
  std::atomic<bool> hold_input_until_released_{false};
  bool ui_block_held_ = false;
  rex::ScopeGuard event_listener_guard_;
  std::atomic<bool> virtual_pad_started_{false};
  std::atomic<bool> guide_started_{false};
  std::atomic<bool> guide_stop_{false};
  std::atomic<bool> stopping_{false};
  std::thread guide_thread_;
};

}  // namespace trials_hd
