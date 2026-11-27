// Regression test for UI theme scaling, PerformanceOverlay sizing/placement,
// and DialogBase dimming/continuous-paint invariants against ReXGlue SDK v0.11.0.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

#include <imgui.h>

#include <rex/ui/style.h>

#include "performance_overlay.h"
#include "ui_theme.h"

namespace {

void Check(bool ok, const char* what) {
  if (!ok) {
    std::cerr << "FAIL: " << what << "\n";
    std::exit(1);
  }
}

class Counter final : public trials_hd::PerformanceOverlay {
 public:
  ImVec2 position{};
  ImVec2 size{};

  bool Draw(ImGuiIO& io) override {
    ImGui::LogToClipboard();
    const bool keep = PerformanceOverlay::Draw(io);
    ImGui::LogFinish();
    ImGui::Begin("##performance_overlay");
    position = ImGui::GetWindowPos();
    size = ImGui::GetWindowSize();
    ImGui::End();
    return keep;
  }
};

}  // namespace

int main() {
  ImGuiContext* ctx = ImGui::CreateContext();
  Check(ctx != nullptr, "Create ImGui context");
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;

  unsigned char* pixels = nullptr;
  int atlas_w = 0;
  int atlas_h = 0;
  io.Fonts->AddFontDefault();
  io.Fonts->GetTexDataAsRGBA32(&pixels, &atlas_w, &atlas_h);
  Check(pixels != nullptr && atlas_w > 0 && atlas_h > 0, "Build default font atlas");

  std::string counter_text;
  ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
  platform.Platform_ClipboardUserData = &counter_text;
  platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) {
    *static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData) = text;
  };

  rex::ui::Style ui_style;
  trials_hd::ApplyUiTheme(ImGui::GetStyle(), ui_style);

  Check(ui_style.menu_dim_color.a >= 0.5f, "Theme sets a visible menu dim scrim");
  Check(std::abs(ui_style.MenuScale(720.0f) - 1.6f) < 1e-4f,
        "MenuScale at 720p matches base 1.6x");
  Check(std::abs(ui_style.MenuScale(1440.0f) - 3.2f) < 1e-4f,
        "MenuScale at 1440p scales proportionally to 3.2x");
  Check(std::abs(ui_style.achievements.window_size.x - 520.0f) < 1e-4f,
        "Achievements overlay width matches Settings menu");

  Counter overlay;
  Check(!overlay.NeedsContinuousPaint(), "FPS counter must not force continuous paint");
  Check(!overlay.WantsBackgroundDim(), "FPS counter must not dim the game");
  Check(!overlay.WantsExclusiveInput(), "FPS counter must not block title input");

  io.DisplaySize = ImVec2(2560.0f, 1440.0f);
  io.DeltaTime = 1.0f / 60.0f;
  ImGui::NewFrame();
  Check(overlay.Draw(io), "FPS counter remains open");
  ImGui::EndFrame();

  Check(counter_text.find_first_of("0123456789") != std::string::npos &&
            counter_text.find_first_not_of("0123456789 \r\n\t") == std::string::npos,
        "FPS counter must render one number without units, stats or a graph");
  Check(std::abs(overlay.position.x - 20.0f) < 0.5f &&
            std::abs(overlay.position.y - 20.0f) < 0.5f,
        "FPS counter must anchor at top-left (20,20 at 1440p)");
  Check(overlay.size.x < 200.0f && overlay.size.y < 80.0f, "FPS counter must remain compact");

  ImGui::DestroyContext(ctx);
  return 0;
}
