// ghwor - the app: the SDK's virtual hooks (rex::ReXApp).

#pragma once

#include <rex/rex_app.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/kernel/xam/module.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/system/online/session_service.h>
#include <rex/system/xthread.h>
#include <rex/ui/imgui_dialog.h>

#include <native_x_renderer/native_x_renderer.h>

#include "native_x_renderer_ghwor.h"
#include "keyboard.h"
#include "options.h"
#include "project.h"
#include "startup.h"
#include "widescreen.h"

class GhworApp : public rex::ReXApp {
 public:
  using rex::ReXApp::ReXApp;

  static std::unique_ptr<rex::ui::WindowedApp> Create(
      rex::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<GhworApp>(new GhworApp(ctx, "ghwor",
        PPCImageConfig));
  }

  // Other hooks the SDK offers (rex/rex_app.h): OnPostInitLogging, OnLoadXexImage, OnPostLoadXexImage,
  // OnCreateDialogs, OnShutdown.
  // Use the "xenos" GPU emulation (rexgpu-xenos.dll) unless another one was given.
  void OnPreSetup(rex::RuntimeConfig& config) override {
    if (config.gpu_plugin.empty()) {
      config.gpu_plugin = "xenos";
    }
  }

  // Game files: without --game_data_root, assets/ next to GHWoRRecomp.exe or the repository's assets/. User data
  // (shader cache, downloadable content; the saves and achievements before the profiles): userdata/ next to the
  // executable; the saves, settings and achievements in the launchers' current profile (src/startup.cpp). The mod
  // packs the launcher switched on (<user data>\Mods\enabled.txt) over the game files.
  void OnConfigurePaths(rex::PathConfig& paths) override {
    if (paths.game_data_root.empty()) {
      paths.game_data_root = ghwor::DefaultGameRoot();
    }
    ghwor::ConfigureUserData(paths.user_data_root, paths.cache_root);
    ghwor::ConfigureProfile(paths.user_data_root);
    // Not in the tool modes (the launcher's achievements list, NativeXRenderer's, a package installed): the game files
    // check's condition, and install_content.
    if (!rex::cvar::Query<bool>("achievements_cache_only") && !native_x_renderer::ToolModeRequested() &&
        rex::cvar::Query<std::string>("install_content").empty()) {
      ghwor::ConfigureModPacks(paths.user_data_root);
    }
  }

  // ghwor.toml with the built-in defaults if it is missing, then (after the SDK loads it) the game files check
  // and GH Warriors of Rock Launcher's options (separate executable, launcher/): ghwor_options.toml, before the window and the GPU
  // are created. The game shows no window of its own. No game files check when the launcher asks for the
  // achievements' list (--achievements_cache_only: no window, a question would wait unseen).
  bool SetupEnvironment() override {
    auto exe_dir = rex::filesystem::GetExecutableFolder();
    ghwor::EnsureDefaultConfig(exe_dir / GAME_CONFIG);
    if (!rex::ReXApp::SetupEnvironment()) return false;
    REXLOG_INFO("[startup] User data: {}", rex::path_to_utf8(user_data_root()));
    ghwor::LogModPacks();
    REXLOG_INFO("[startup] {}", native_x_renderer::Describe());
    if (!rex::cvar::Query<bool>("achievements_cache_only") && !native_x_renderer::ToolModeRequested() &&
        !ghwor::CheckGameFiles(game_data_root())) {
      return false;
    }
    ghwor::LoadLauncherOptions(exe_dir / GAME_OPTIONS, ghwor::GpuPluginPath());
    return true;
  }

  // NativeXRenderer's tool modes (D129), instead of the game: the launcher's "Compiling shaders"
  // (--native_x_renderer_prepare_pipelines) and the developers' pipeline list (--native_x_renderer_make_pipeline_list),
  // with the launcher's options already applied, so the pipelines are the ones the game will ask for.
  bool OnToolMode() override {
    if (!native_x_renderer::ToolModeRequested()) return false;
    native_x_renderer::RunToolMode(ghwor::NativeXRendererProfile(), game_data_root(), cache_root());
    return true;
  }

  // Window title (the SDK sets "<app name> <SDK build stamp>"), then NativeXRenderer, before the guest starts: its
  // hooks (src/native_x_renderer_ghwor.cpp) are pass-throughs until it is initialized; then ultrawide
  // (src/widescreen.cpp): the cameras' aspect ratio follows the window.
  void OnPostSetup() override {
    if (window()) {
      window()->SetTitle(GAME_TITLE);
    }
    native_x_renderer::Initialize(ghwor::NativeXRendererProfile(),
                                  runtime() ? runtime()->graphics_system() : nullptr, window(),
                                  runtime() ? runtime()->cache_root() : std::filesystem::path());
    if (window()) {
      ghwor::SetOutputSize(window()->GetActualPhysicalWidth(), window()->GetActualPhysicalHeight());
    }
    ghwor::InitializeKeyboard();
    // Online play: a friend's invite shows at once (a card, START held to join; rex/ui/overlay/invite_prompt.h), and
    // an accepted one is told to the game only in the menus: never over the highway, nor while a loading screen is
    // up. In GH Metallica an invite told while the game loaded its menus after leaving a song joined the party as the
    // lobby menu was being built and crashed (its local_docs/51).
    rex::system::online::SessionService::SetDefaultInviteGate(
        [] { return !ghwor::SongShown() && !ghwor::LoadingShown(); });
  }
  void OnWindowPixelSizeChanged(uint32_t pixel_width, uint32_t pixel_height) override {
    ghwor::SetOutputSize(pixel_width, pixel_height);
  }

  // Ultrawide's black bars outside a song (src/widescreen.cpp): a dialog of the SDK's ImGui layer, gone before it.
  void OnCreateDialogs(rex::ui::ImGuiDrawer* drawer) override { menu_bars_ = ghwor::CreateMenuBars(drawer); }
  void OnShutdown() override { menu_bars_.reset(); }

  // On exit, log whether the game asked to launch another executable.
  void OnGuestThreadExit(rex::system::XThread* thread) override {
    (void)thread;
    auto* rt = runtime();
    if (!rt || !rt->kernel_state()) return;
    auto xam = rt->kernel_state()->GetKernelModule<rex::kernel::xam::XamModule>("xam.xex");
    if (!xam) return;
    auto& ld = xam->loader_data();
    REXLOG_INFO("[ghwor] Title exited. launch_path='{}' flags=0x{:X} launch_data={} bytes",
                ld.launch_path, ld.launch_flags, ld.launch_data.size());
  }

 private:
  std::unique_ptr<rex::ui::ImGuiDialog> menu_bars_;
};
