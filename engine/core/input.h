#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace rts {

enum class InputDevice : uint8_t {
    None    = 0,
    Key     = 1,
    Mouse   = 2,
    Gamepad = 3,
};

struct InputCode {
    InputDevice device = InputDevice::None;
    uint16_t    code   = 0;

    bool valid() const { return device != InputDevice::None; }
    bool operator==(const InputCode& o) const { return device == o.device && code == o.code; }
    bool operator!=(const InputCode& o) const { return !(*this == o); }
    bool operator<(const InputCode& o) const {
        if (device != o.device) return static_cast<uint8_t>(device) < static_cast<uint8_t>(o.device);
        return code < o.code;
    }

    static InputCode key(SDL_Scancode sc)           { return {InputDevice::Key, static_cast<uint16_t>(sc)}; }
    static InputCode mouse(uint8_t btn)             { return {InputDevice::Mouse, btn}; }
    static InputCode gamepad(SDL_GamepadButton btn) { return {InputDevice::Gamepad, static_cast<uint16_t>(btn)}; }
};

struct InputChord {
    static constexpr uint32_t kMaxKeys = 3;
    std::array<InputCode, kMaxKeys> keys{};
    uint8_t                         count = 0;

    bool empty() const { return count == 0; }
    void add(InputCode c);
    void normalize();
    bool operator==(const InputChord& o) const;
    std::string to_string() const;
    static InputChord parse(const std::string& str);
};

struct InputBinding {
    static constexpr uint32_t kMaxSteps = 3;
    std::array<InputChord, kMaxSteps> steps{};
    uint8_t                           step_count = 0;

    bool empty() const { return step_count == 0; }
    void push_step(const InputChord& ch);
    std::string to_string() const;
    std::string serialize() const;
    static InputBinding parse(const std::string& str);
};

using ActionId = uint32_t;
inline constexpr ActionId kInvalidAction = 0xFFFFFFFFu;

struct ActionTemplate {
    std::string key;
    std::string label;
    std::string category;
    std::string default_primary;
    std::string default_alt;
};

struct ActionEntry {
    ActionTemplate tpl;
    InputBinding   slots[2];
    bool           pressed = false;
};

struct InputSeqStep {
    InputChord chord;
    uint64_t   time_ms = 0;
};

struct InputMap {
    static constexpr uint64_t kSeqTimeoutMs  = 700;
    static constexpr uint64_t kCapAutoSaveMs = 900;

    std::vector<ActionEntry>                  actions;
    std::unordered_map<std::string, ActionId> lookup;
    std::vector<InputCode>                    held;
    std::vector<InputSeqStep>                 seq_hist;

    bool         capturing     = false;
    ActionId     cap_action    = kInvalidAction;
    int          cap_slot      = 0;
    InputBinding cap_binding{};
    uint64_t     cap_last_ms   = 0;
    bool         cap_committed = false;
};

ActionId input_register_action(InputMap* map, const ActionTemplate& tpl);
ActionId input_find_action(const InputMap* map, const std::string& key);
void     input_reset_defaults(InputMap* map);

bool input_load_template(InputMap* map, const std::string& path);
bool input_load_bindings(InputMap* map, const std::string& path);
bool input_save_bindings(const InputMap* map, const std::string& path);

void input_set_binding(InputMap* map, ActionId id, int slot, const InputBinding& b);
const InputBinding& input_get_binding(const InputMap* map, ActionId id, int slot);

void input_begin_frame(InputMap* map, uint64_t now_ms);
void input_process_event(InputMap* map, const SDL_Event& ev, uint64_t now_ms, bool allow_mouse_triggers = true);

bool input_pressed(const InputMap* map, ActionId id);
bool input_down(const InputMap* map, ActionId id);

void input_start_capture(InputMap* map, ActionId id, int slot, uint64_t now_ms);
void input_cancel_capture(InputMap* map);
void input_clear_capture_slot(InputMap* map);
void input_commit_capture(InputMap* map);
bool input_consume_capture_committed(InputMap* map);

std::string input_capture_preview(const InputMap* map);
std::string input_pending_sequence(const InputMap* map);

} // namespace rts
