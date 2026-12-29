// main.cpp - NewEngine entry point. Lobby first.
//
// Windows: full lobby app (window + DX11 showcase, character loaded
// from lobby_assets.ff with placeholder fallback).
// Elsewhere: LobbyApp's headless fallback ticks lobby state + UI and
// still exercises character loading, for CI and Linux dev machines.
//
// Model viewer mode: `NewEngine --viewer <asset>` (see
// app/model_viewer.h) renders an orbit preview instead of the lobby.
// Dedicated server mode: `NewEngine --dedicated` (see
// server/dedicated_server.h) hosts headless, no window, admin
// console on stdin.
#include "app/lobby_app.h"
#include "app/model_viewer.h"
#include "server/dedicated_server.h"

int main(int argc, char** argv) {
    if (ne::server::WantsDedicatedServer(argc, argv))
        return ne::server::RunDedicatedServerCli(argc, argv);
    if (ne::app::WantsModelViewer(argc, argv))
        return ne::app::RunModelViewerCli(argc, argv);
    ne::app::LobbyApp app;
    return app.Run(argc, argv);
}
