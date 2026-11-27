// trials_hd - performance overlay (see performance_overlay.h).

#include "performance_overlay.h"

#include <algorithm>
#include <memory>
#include <string>

#include <imgui.h>

#include "settings.h"
#include <rex/perf/frame_timing.h>

namespace trials_hd {

namespace {

rex::ScopeGuard g_overlay_guard;
std::unique_ptr<PerformanceOverlay> g_overlay;

int FpsLimit() {
  return GetSettingInt("gpu.xenos.present_fps_limit", 0);
}

}  // namespace

bool PerformanceOverlay::Draw(ImGuiIO& io) {
  const rex::perf::FrameTiming t = rex::perf::GetFrameTiming();

  // Smooth for the frame rate the player asked for (at most 60): green at it,
  // yellow when visibly short of it, red when far below.
  const int limit = FpsLimit();
  const double target = limit > 0 ? std::min(limit, 60) : 60;
  const ImVec4 color = t.fps >= target * 0.95   ? ImVec4(0.45f, 1.00f, 0.45f, 1.0f)
                       : t.fps >= target * 0.75 ? ImVec4(1.00f, 0.85f, 0.30f, 1.0f)
                                                : ImVec4(1.00f, 0.40f, 0.40f, 1.0f);

  const float scale = std::max(1.0f, io.DisplaySize.y / 720.0f);
  const float pad = 10.0f * scale;
  ImGui::SetNextWindowPos(ImVec2(pad, pad), ImGuiCond_Always);
  ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * scale * 2.0f);
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_AlwaysAutoResize;
  if (ImGui::Begin("##performance_overlay", nullptr, flags)) {
    ImGui::TextColored(color, "%.0f", t.fps);
  }
  ImGui::End();
  ImGui::PopFont();
  return true;
}

void SyncPerformanceOverlay(rex::ui::IUISystem& ui) {
  const bool show = GetTrialsSettings().show_performance_overlay.Get();
  if (show && !g_overlay) {
    g_overlay = std::make_unique<PerformanceOverlay>();
    g_overlay_guard = ui.AddDialog(*g_overlay);
  } else if (!show && g_overlay) {
    ShutdownPerformanceOverlay();
  }
}

void ShutdownPerformanceOverlay() {
  g_overlay_guard = {};
  g_overlay.reset();
}

void TogglePerformanceOverlay(rex::ui::IUISystem& ui) {
  auto& setting = GetTrialsSettings().show_performance_overlay;
  (void)setting.SetText(rex::SettingLayer::kRuntime, setting.Get() ? "false" : "true");
  SyncPerformanceOverlay(ui);
}

}  // namespace trials_hd
