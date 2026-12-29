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

struct UiSystem {
    UiImpl*                     impl             = nullptr;
    GraphicsSettings*           settings         = nullptr;
    InputMap*                   input            = nullptr;
    bool                        menu_open        = true;
    int                         screen           = 0; // 0 = Main, 1 = Settings, 2 = Editor
    bool                        editor_active    = false;
    bool                        quit_requested   = false;
    bool                        settings_changed = false;
    bool                        display_changed  = false;
    bool                        bindings_changed = false;
    std::vector<UiEditorAction> editor_actions;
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

void ui_set_menu_open(UiSystem* ui, bool open);
bool ui_is_menu_open(const UiSystem* ui);
bool ui_consume_quit(UiSystem* ui);
bool ui_consume_settings_changed(UiSystem* ui);
bool ui_consume_display_changed(UiSystem* ui);
bool ui_consume_bindings_changed(UiSystem* ui);
void ui_consume_editor_actions(UiSystem* ui, std::vector<UiEditorAction>* out);

} // namespace rts
