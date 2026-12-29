#include "core/input.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace rts {

namespace {

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

bool is_modifier_code(InputCode c) {
    if (c.device != InputDevice::Key) return false;
    switch (static_cast<SDL_Scancode>(c.code)) {
        case SDL_SCANCODE_LCTRL:  case SDL_SCANCODE_RCTRL:
        case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT:
        case SDL_SCANCODE_LALT:   case SDL_SCANCODE_RALT:
        case SDL_SCANCODE_LGUI:   case SDL_SCANCODE_RGUI:
            return true;
        default: return false;
    }
}

std::string input_code_to_string(InputCode c) {
    if (!c.valid()) return "";
    if (c.device == InputDevice::Key) {
        auto sc = static_cast<SDL_Scancode>(c.code);
        switch (sc) {
            case SDL_SCANCODE_LSHIFT: return "LShift";
            case SDL_SCANCODE_RSHIFT: return "RShift";
            case SDL_SCANCODE_LCTRL:  return "LCtrl";
            case SDL_SCANCODE_RCTRL:  return "RCtrl";
            case SDL_SCANCODE_LALT:   return "LAlt";
            case SDL_SCANCODE_RALT:   return "RAlt";
            case SDL_SCANCODE_LGUI:   return "LSuper";
            case SDL_SCANCODE_RGUI:   return "RSuper";
            default: break;
        }
        const char* name = SDL_GetScancodeName(sc);
        return (name && name[0]) ? std::string(name) : ("Key" + std::to_string(c.code));
    }
    if (c.device == InputDevice::Mouse) {
        switch (c.code) {
            case SDL_BUTTON_LEFT:   return "MB:Left";
            case SDL_BUTTON_RIGHT:  return "MB:Right";
            case SDL_BUTTON_MIDDLE: return "MB:Mid";
            case SDL_BUTTON_X1:     return "MB:X1";
            case SDL_BUTTON_X2:     return "MB:X2";
            default:                return "MB:" + std::to_string(c.code);
        }
    }
    if (c.device == InputDevice::Gamepad) {
        const char* name = SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(c.code));
        return std::string("GP:") + (name ? name : std::to_string(c.code));
    }
    return "";
}

InputCode parse_input_code(const std::string& raw) {
    std::string s = trim(raw);
    if (s.empty()) return {};

    if (s == "LShift") return InputCode::key(SDL_SCANCODE_LSHIFT);
    if (s == "RShift") return InputCode::key(SDL_SCANCODE_RSHIFT);
    if (s == "LCtrl")  return InputCode::key(SDL_SCANCODE_LCTRL);
    if (s == "RCtrl")  return InputCode::key(SDL_SCANCODE_RCTRL);
    if (s == "LAlt")   return InputCode::key(SDL_SCANCODE_LALT);
    if (s == "RAlt")   return InputCode::key(SDL_SCANCODE_RALT);
    if (s == "LSuper") return InputCode::key(SDL_SCANCODE_LGUI);
    if (s == "RSuper") return InputCode::key(SDL_SCANCODE_RGUI);

    if (s.rfind("MB:", 0) == 0) {
        std::string b = s.substr(3);
        if (b == "Left")  return InputCode::mouse(SDL_BUTTON_LEFT);
        if (b == "Right") return InputCode::mouse(SDL_BUTTON_RIGHT);
        if (b == "Mid")   return InputCode::mouse(SDL_BUTTON_MIDDLE);
        if (b == "X1")    return InputCode::mouse(SDL_BUTTON_X1);
        if (b == "X2")    return InputCode::mouse(SDL_BUTTON_X2);
        return InputCode::mouse(static_cast<uint8_t>(std::atoi(b.c_str())));
    }
    if (s.rfind("GP:", 0) == 0) {
        SDL_GamepadButton btn = SDL_GetGamepadButtonFromString(s.substr(3).c_str());
        return (btn != SDL_GAMEPAD_BUTTON_INVALID) ? InputCode::gamepad(btn) : InputCode{};
    }
    SDL_Scancode sc = SDL_GetScancodeFromName(s.c_str());
    return (sc != SDL_SCANCODE_UNKNOWN) ? InputCode::key(sc) : InputCode{};
}

void set_held(InputMap* map, InputCode c, bool down) {
    auto it = std::find(map->held.begin(), map->held.end(), c);
    if (down) {
        if (it == map->held.end()) map->held.push_back(c);
    } else if (it != map->held.end()) {
        map->held.erase(it);
    }
}

bool is_held(const InputMap* map, InputCode c) {
    return std::find(map->held.begin(), map->held.end(), c) != map->held.end();
}

bool is_chord_held(const InputMap* map, const InputChord& ch) {
    if (ch.empty()) return false;
    for (uint8_t i = 0; i < ch.count; ++i) {
        if (!is_held(map, ch.keys[i])) return false;
    }
    return true;
}

InputChord build_chord_from_trigger(const InputMap* map, InputCode trigger) {
    InputChord ch;
    for (InputCode h : map->held) {
        if (h != trigger && is_modifier_code(h)) ch.add(h);
    }
    ch.add(trigger);
    return ch;
}

bool matches_prefix(const InputMap* map, const InputBinding& b) {
    if (map->seq_hist.empty() || map->seq_hist.size() >= b.step_count) return false;
    for (size_t len = std::min(map->seq_hist.size(), static_cast<size_t>(b.step_count - 1)); len >= 1; --len) {
        bool ok = true;
        for (size_t j = 0; j < len; ++j) {
            if (!(map->seq_hist[map->seq_hist.size() - len + j].chord == b.steps[j])) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

void record_capture_step(InputMap* map, InputCode trigger, uint64_t now_ms) {
    map->cap_binding.push_step(build_chord_from_trigger(map, trigger));
    map->cap_last_ms = now_ms;
    if (map->cap_binding.step_count >= InputBinding::kMaxSteps) {
        input_commit_capture(map);
    }
}

void handle_capture_key_down(InputMap* map, SDL_Scancode sc, InputCode c, uint64_t now_ms) {
    if (sc == SDL_SCANCODE_ESCAPE) { input_cancel_capture(map); return; }
    if (sc == SDL_SCANCODE_BACKSPACE && map->cap_binding.empty()) { input_clear_capture_slot(map); return; }
    if ((sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER) && !map->cap_binding.empty()) {
        input_commit_capture(map);
        return;
    }
    if (is_modifier_code(c)) return;
    record_capture_step(map, c, now_ms);
}

void on_input_pressed(InputMap* map, InputCode trigger, uint64_t now_ms) {
    if (is_modifier_code(trigger)) return;

    InputChord ch = build_chord_from_trigger(map, trigger);
    map->seq_hist.push_back({ch, now_ms});
    if (map->seq_hist.size() > 4) map->seq_hist.erase(map->seq_hist.begin());

    int best_score = 0;
    std::vector<ActionId> matched;

    for (ActionId i = 0; i < static_cast<ActionId>(map->actions.size()); ++i) {
        for (int s = 0; s < 2; ++s) {
            const InputBinding& b = map->actions[i].slots[s];
            if (b.empty() || b.step_count > map->seq_hist.size()) continue;

            bool ok = true;
            size_t start = map->seq_hist.size() - b.step_count;
            for (uint8_t step = 0; step < b.step_count; ++step) {
                if (!(map->seq_hist[start + step].chord == b.steps[step])) { ok = false; break; }
                if (step > 0 && (map->seq_hist[start + step].time_ms - map->seq_hist[start + step - 1].time_ms) > InputMap::kSeqTimeoutMs) {
                    ok = false; break;
                }
            }
            if (!ok) continue;

            int score = b.step_count * 100 + b.steps[b.step_count - 1].count * 10;
            if (score > best_score) {
                best_score = score;
                matched.clear();
                matched.push_back(i);
            } else if (score == best_score) {
                matched.push_back(i);
            }
        }
    }

    if (!matched.empty()) {
        for (ActionId id : matched) map->actions[id].pressed = true;
        if (best_score >= 200) map->seq_hist.clear();
    }
}

} // namespace

void InputChord::add(InputCode c) {
    if (!c.valid() || count >= kMaxKeys) return;
    for (uint8_t i = 0; i < count; ++i) {
        if (keys[i] == c) return;
    }
    keys[count++] = c;
    normalize();
}

void InputChord::normalize() {
    std::sort(keys.begin(), keys.begin() + count, [](InputCode a, InputCode b) {
        bool ma = is_modifier_code(a), mb = is_modifier_code(b);
        if (ma != mb) return ma;
        return a < b;
    });
}

bool InputChord::operator==(const InputChord& o) const {
    if (count != o.count) return false;
    for (uint8_t i = 0; i < count; ++i) {
        if (keys[i] != o.keys[i]) return false;
    }
    return true;
}

std::string InputChord::to_string() const {
    std::string out;
    for (uint8_t i = 0; i < count; ++i) {
        if (i > 0) out += "+";
        out += input_code_to_string(keys[i]);
    }
    return out;
}

InputChord InputChord::parse(const std::string& str) {
    InputChord ch;
    size_t pos = 0;
    while (pos < str.size()) {
        size_t sep = str.find('+', pos);
        std::string tok = (sep == std::string::npos) ? str.substr(pos) : str.substr(pos, sep - pos);
        ch.add(parse_input_code(tok));
        if (sep == std::string::npos) break;
        pos = sep + 1;
    }
    return ch;
}

void InputBinding::push_step(const InputChord& ch) {
    if (ch.empty() || step_count >= kMaxSteps) return;
    steps[step_count++] = ch;
}

std::string InputBinding::to_string() const {
    if (step_count == 0) return "---";
    std::string out;
    for (uint8_t i = 0; i < step_count; ++i) {
        if (i > 0) out += " -> ";
        out += steps[i].to_string();
    }
    return out;
}

std::string InputBinding::serialize() const {
    std::string out;
    for (uint8_t i = 0; i < step_count; ++i) {
        if (i > 0) out += "->";
        out += steps[i].to_string();
    }
    return out;
}

InputBinding InputBinding::parse(const std::string& str) {
    InputBinding b;
    std::string s = trim(str);
    if (s.empty() || s == "---" || s == "none") return b;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t sep = s.find("->", pos);
        std::string tok = (sep == std::string::npos) ? s.substr(pos) : s.substr(pos, sep - pos);
        b.push_step(InputChord::parse(tok));
        if (sep == std::string::npos) break;
        pos = sep + 2;
    }
    return b;
}

ActionId input_register_action(InputMap* map, const ActionTemplate& tpl) {
    if (!map || tpl.key.empty()) return kInvalidAction;
    if (auto it = map->lookup.find(tpl.key); it != map->lookup.end()) {
        auto& e = map->actions[it->second];
        e.tpl = tpl;
        e.slots[0] = InputBinding::parse(tpl.default_primary);
        e.slots[1] = InputBinding::parse(tpl.default_alt);
        return it->second;
    }
    ActionId id = static_cast<ActionId>(map->actions.size());
    ActionEntry entry{};
    entry.tpl      = tpl;
    entry.slots[0] = InputBinding::parse(tpl.default_primary);
    entry.slots[1] = InputBinding::parse(tpl.default_alt);
    map->actions.push_back(std::move(entry));
    map->lookup[tpl.key] = id;
    return id;
}

ActionId input_find_action(const InputMap* map, const std::string& key) {
    if (!map) return kInvalidAction;
    auto it = map->lookup.find(key);
    return (it != map->lookup.end()) ? it->second : kInvalidAction;
}

void input_reset_defaults(InputMap* map) {
    if (!map) return;
    for (auto& e : map->actions) {
        e.slots[0] = InputBinding::parse(e.tpl.default_primary);
        e.slots[1] = InputBinding::parse(e.tpl.default_alt);
    }
}

// Template format per line: key ; label ; category ; primary | alt
bool input_load_template(InputMap* map, const std::string& path) {
    if (!map) return false;
    std::ifstream f(path);
    if (!f) return false;

    std::string line;
    while (std::getline(f, line)) {
        if (auto hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        line = trim(line);
        if (line.empty()) continue;

        std::vector<std::string> parts;
        std::stringstream ss(line);
        std::string tok;
        while (std::getline(ss, tok, ';')) parts.push_back(trim(tok));
        if (parts.size() < 4) continue;

        ActionTemplate tpl{};
        tpl.key      = parts[0];
        tpl.label    = parts[1];
        tpl.category = parts[2];
        auto bar = parts[3].find('|');
        if (bar == std::string::npos) {
            tpl.default_primary = trim(parts[3]);
        } else {
            tpl.default_primary = trim(parts[3].substr(0, bar));
            tpl.default_alt     = trim(parts[3].substr(bar + 1));
        }
        input_register_action(map, tpl);
    }
    return true;
}

bool input_load_bindings(InputMap* map, const std::string& path) {
    if (!map) return false;
    std::ifstream f(path);
    if (!f) return false;

    std::string line;
    while (std::getline(f, line)) {
        if (auto hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string k = trim(line.substr(0, eq));
        std::string v = trim(line.substr(eq + 1));
        ActionId id = input_find_action(map, k);
        if (id == kInvalidAction) continue;

        auto bar = v.find('|');
        if (bar == std::string::npos) {
            map->actions[id].slots[0] = InputBinding::parse(v);
            map->actions[id].slots[1] = {};
        } else {
            map->actions[id].slots[0] = InputBinding::parse(v.substr(0, bar));
            map->actions[id].slots[1] = InputBinding::parse(v.substr(bar + 1));
        }
    }
    return true;
}

bool input_save_bindings(const InputMap* map, const std::string& path) {
    if (!map) return false;
    std::ofstream f(path);
    if (!f) return false;
    for (const auto& e : map->actions) {
        std::string s0 = e.slots[0].serialize();
        std::string s1 = e.slots[1].serialize();
        f << e.tpl.key << " = " << (s0.empty() ? "none" : s0);
        if (!s1.empty()) f << " | " << s1;
        f << "\n";
    }
    return true;
}

void input_set_binding(InputMap* map, ActionId id, int slot, const InputBinding& b) {
    if (!map || id >= map->actions.size() || slot < 0 || slot > 1) return;
    map->actions[id].slots[slot] = b;
}

const InputBinding& input_get_binding(const InputMap* map, ActionId id, int slot) {
    static const InputBinding kEmpty{};
    if (!map || id >= map->actions.size()) return kEmpty;
    return map->actions[id].slots[slot & 1];
}

void input_begin_frame(InputMap* map, uint64_t now_ms) {
    if (!map) return;
    for (auto& e : map->actions) e.pressed = false;
    if (!map->seq_hist.empty() && (now_ms - map->seq_hist.back().time_ms) > InputMap::kSeqTimeoutMs) {
        map->seq_hist.clear();
    }
    if (map->capturing && !map->cap_binding.empty() && (now_ms - map->cap_last_ms) >= InputMap::kCapAutoSaveMs) {
        input_commit_capture(map);
    }
}

void input_process_event(InputMap* map, const SDL_Event& ev, uint64_t now_ms, bool allow_mouse_triggers) {
    if (!map) return;
    if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
        InputCode c = InputCode::key(ev.key.scancode);
        set_held(map, c, true);
        if (map->capturing) handle_capture_key_down(map, ev.key.scancode, c, now_ms);
        else                on_input_pressed(map, c, now_ms);
    } else if (ev.type == SDL_EVENT_KEY_UP) {
        set_held(map, InputCode::key(ev.key.scancode), false);
    } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        InputCode c = InputCode::mouse(ev.button.button);
        set_held(map, c, true);
        if (map->capturing && ev.button.button != SDL_BUTTON_LEFT && ev.button.button != SDL_BUTTON_RIGHT) {
            record_capture_step(map, c, now_ms);
        } else if (!map->capturing && allow_mouse_triggers) {
            on_input_pressed(map, c, now_ms);
        }
    } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP) {
        set_held(map, InputCode::mouse(ev.button.button), false);
    } else if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        InputCode c = InputCode::gamepad(static_cast<SDL_GamepadButton>(ev.gbutton.button));
        set_held(map, c, true);
        if (map->capturing) record_capture_step(map, c, now_ms);
        else                on_input_pressed(map, c, now_ms);
    } else if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
        set_held(map, InputCode::gamepad(static_cast<SDL_GamepadButton>(ev.gbutton.button)), false);
    }
}

bool input_pressed(const InputMap* map, ActionId id) {
    if (!map || id >= map->actions.size()) return false;
    return map->actions[id].pressed;
}

bool input_down(const InputMap* map, ActionId id) {
    if (!map || map->capturing || id >= map->actions.size()) return false;
    const auto& e = map->actions[id];
    for (int s = 0; s < 2; ++s) {
        if (e.slots[s].step_count == 1 && is_chord_held(map, e.slots[s].steps[0])) return true;
    }
    return false;
}

void input_start_capture(InputMap* map, ActionId id, int slot, uint64_t now_ms) {
    if (!map || id >= map->actions.size()) return;
    map->capturing     = true;
    map->cap_action    = id;
    map->cap_slot      = slot & 1;
    map->cap_binding   = {};
    map->cap_last_ms   = now_ms;
    map->cap_committed = false;
    map->seq_hist.clear();
}

void input_cancel_capture(InputMap* map) {
    if (!map) return;
    map->capturing   = false;
    map->cap_binding = {};
}

void input_clear_capture_slot(InputMap* map) {
    if (!map || !map->capturing || map->cap_action >= map->actions.size()) return;
    map->actions[map->cap_action].slots[map->cap_slot] = {};
    map->capturing     = false;
    map->cap_committed = true;
}

void input_commit_capture(InputMap* map) {
    if (!map || !map->capturing) return;
    if (!map->cap_binding.empty() && map->cap_action < map->actions.size()) {
        map->actions[map->cap_action].slots[map->cap_slot] = map->cap_binding;
        map->cap_committed = true;
    }
    map->capturing   = false;
    map->cap_binding = {};
}

bool input_consume_capture_committed(InputMap* map) {
    if (!map) return false;
    bool v = map->cap_committed;
    map->cap_committed = false;
    return v;
}

std::string input_capture_preview(const InputMap* map) {
    if (!map || !map->capturing) return "";
    return map->cap_binding.empty() ? "Press key / chord / sequence..." : (map->cap_binding.to_string() + " -> ...");
}

std::string input_pending_sequence(const InputMap* map) {
    if (!map || map->capturing || map->seq_hist.empty()) return "";
    for (const auto& e : map->actions) {
        for (int s = 0; s < 2; ++s) {
            if (e.slots[s].step_count > 1 && matches_prefix(map, e.slots[s])) {
                std::string out;
                for (size_t i = 0; i < map->seq_hist.size(); ++i) {
                    if (i > 0) out += " -> ";
                    out += map->seq_hist[i].chord.to_string();
                }
                return out + " -> ...";
            }
        }
    }
    return "";
}

} // namespace rts
