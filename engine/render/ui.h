#pragma once

#include "core/config.h"
#include "core/gpu.h"
#include "core/input.h"

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>
#include <vector>

namespace rts {

struct UiImpl;

enum class UiEditorCmd : uint8_t {
    None = 0,
    OpenModelViewer,
    CloseEditor,
    RefreshAssets,
    SelectMesh,
    ReloadMesh,
    SelectTrimsheet,
    SelectSocket,
    FocusSocket,
    ToggleSocketFx,
    ToggleSockets,
    ToggleGrid,
    ToggleBounds,
};

struct UiEditorAction {
    UiEditorCmd cmd   = UiEditorCmd::None;
    int         index = -1;
};

enum class UiMatchCmd : uint8_t {
    None = 0,
    HostLobby,
    JoinLobby,
    LeaveLobby,
    SelectLobbyMap,
    SelectLobbyDeck,
    ToggleReady,
    ArmDeployUnit,
    ToggleTestTeam,
    ToggleFogDebug,
    LeaveMatch,
};

struct UiMatchAction {
    UiMatchCmd  cmd   = UiMatchCmd::None;
    int         index = -1;
    std::string text;
    std::string text2;
};

struct UiDeckUnitInfo {
    int         id      = 0;
    std::string label;
    bool        in_deck = false;
};

struct UiLobbyPlayerInfo {
    std::string name;
    std::string deck_name;
    bool        ready     = false;
    bool        is_leader = false;
};

struct UiSystem {
    UiImpl*                     impl             = nullptr;
    GraphicsSettings*           settings         = nullptr;
    InputMap*                   input            = nullptr;
    bool                        menu_open        = true;
    int                         screen           = 0; // 0=Main, 1=Settings, 2=Editor, 4=Play, 5=Lobby
    bool                        editor_active    = false;
    bool                        in_match         = false;
    bool                        quit_requested   = false;
    bool                        settings_changed = false;
    bool                        display_changed  = false;
    bool                        bindings_changed = false;
    std::vector<UiEditorAction> editor_actions;
    std::vector<UiMatchAction>  match_actions;
};

bool ui_init(UiSystem* ui, GpuContext* gpu, GraphicsSettings* settings, InputMap* input, const std::string& ui_dir);
void ui_shutdown(UiSystem* ui);
void ui_resize(UiSystem* ui, uint32_t fb_w, uint32_t fb_h, float dpi);
void ui_process_event(UiSystem* ui, SDL_Window* window, SDL_Event* ev);
bool ui_wants_mouse(const UiSystem* ui);
void ui_sync(UiSystem* ui);
void ui_update_and_render(UiSystem* ui, uint32_t fb_w, uint32_t fb_h);

void ui_sync_model_viewer(
    UiSystem* ui,
    const std::vector<std::string>& meshes, int sel_mesh,
    const std::vector<std::string>& trims, int sel_trim,
    const std::string& info_text,
    const std::vector<std::string>& socket_names,
    const std::vector<uint8_t>& socket_fx, int sel_socket,
    bool show_sockets, bool show_grid, bool show_bounds);

void ui_sync_lobby(
    UiSystem* ui,
    bool is_leader,
    const std::string& status,
    const std::string& host_ip,
    uint16_t host_port,
    const std::vector<std::string>& maps, int sel_map, const std::string& map_label,
    const std::vector<std::string>& deck_names, int sel_deck,
    bool local_ready,
    const std::vector<UiLobbyPlayerInfo>& players);

void ui_sync_match(
    UiSystem* ui,
    bool in_match,
    const std::string& status,
    const std::vector<UiDeckUnitInfo>& deploy_units,
    int armed_unit_id,
    bool sandbox_tools = false,
    int active_team = 0,
    bool reveal_all = false);

void ui_set_menu_open(UiSystem* ui, bool open);
bool ui_is_menu_open(const UiSystem* ui);
void ui_set_screen(UiSystem* ui, int screen);
bool ui_consume_quit(UiSystem* ui);
bool ui_consume_settings_changed(UiSystem* ui);
bool ui_consume_display_changed(UiSystem* ui);
bool ui_consume_bindings_changed(UiSystem* ui);
void ui_consume_editor_actions(UiSystem* ui, std::vector<UiEditorAction>* out);
void ui_consume_match_actions(UiSystem* ui, std::vector<UiMatchAction>* out);

} // namespace rts
