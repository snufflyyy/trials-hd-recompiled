// trials_hd - Application entry point.

#include "trials_hd_app.h"

namespace {

int TrialsHdMain(trials_hd::TrialsHdApp& app, const rex::CLIArgList& args) {
  if (app.Init(args)) {
    while (app.IsInstallerOpen() && app.RunFrame()) {}
    if (!rex::app::IsShutdownRequested() && app.LaunchTitle()) {
      app.Run();
    }
  }
  return app.Shutdown();
}

}  // namespace

REX_TITLE_APP_MAIN(trials_hd::TrialsHdApp, TrialsHdMain)
