#pragma once

#include "lockstep/frame.hpp"
#include "lockstep/types.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace game {

enum class AiEventKind : uint8_t {
    SpawnUnit   = 0,
    MoveUnit    = 1,
    SetAltitude = 2,
    ToggleRadar = 3,
};

struct AiEvent {
    uint32_t    tick        = 1;
    uint8_t     team        = 0;
    AiEventKind kind        = AiEventKind::SpawnUnit;
    uint16_t    unit_def_id = 0;
    uint32_t    unit_tag    = 0;
    double      x           = 0.0;
    double      z           = 0.0;
    uint8_t     flag        = 0;
};

struct AiScript {
    std::vector<AiEvent> events;
};

struct AiRunner {
    AiScript                                       script;
    size_t                                         cursor = 0;
    std::unordered_map<uint32_t, lockstep::Entity> tag_to_entity;
    std::vector<uint32_t>                          pending_spawn_tags;
    std::vector<AiEvent>                           deferred_events;
    std::unordered_set<uint32_t>                   bound_entities;
};

void ai_runner_init(AiRunner* runner, const AiScript& script);
void ai_runner_reset(AiRunner* runner);

void ai_runner_step_tick(
    AiRunner* runner,
    lockstep::Tick next_tick,
    const lockstep::Frame* cur_frame,
    std::vector<lockstep::CmdPacket>* out_cmds);

} // namespace game
