#include "ai_script.h"
#include "game_sim.h"
#include "lockstep/protocol.hpp"

#include <algorithm>

namespace game {

namespace {

bool is_pending_tag(const std::vector<uint32_t>& pending, uint32_t tag) {
    return std::find(pending.begin(), pending.end(), tag) != pending.end();
}

void emit_unit_order(
    const AiEvent& ev,
    lockstep::Entity ent,
    std::vector<lockstep::CmdPacket>* out_cmds)
{
    lockstep::CmdPacket pkt{};
    if (ev.kind == AiEventKind::MoveUnit) {
        CmdAirMove cmd{};
        cmd.entity_raw = ent.raw;
        cmd.target_x   = ev.x;
        cmd.target_z   = ev.z;
        pkt            = lockstep::cmd_pack(kCmdAirMove, cmd);
    } else if (ev.kind == AiEventKind::SetAltitude) {
        CmdAirAltitude cmd{};
        cmd.entity_raw    = ent.raw;
        cmd.altitude_mode = ev.flag;
        pkt               = lockstep::cmd_pack(kCmdAirAltitude, cmd);
    } else if (ev.kind == AiEventKind::ToggleRadar) {
        CmdToggleRadar cmd{};
        cmd.entity_raw = ent.raw;
        cmd.enabled    = ev.flag;
        pkt            = lockstep::cmd_pack(kCmdToggleRadar, cmd);
    } else {
        return;
    }
    pkt.player_id = ev.team;
    out_cmds->push_back(pkt);
}

} // namespace

void ai_runner_init(AiRunner* runner, const AiScript& script) {
    if (!runner) return;
    runner->script = script;
    std::stable_sort(
        runner->script.events.begin(),
        runner->script.events.end(),
        [](const AiEvent& a, const AiEvent& b) { return a.tick < b.tick; });
    ai_runner_reset(runner);
}

void ai_runner_reset(AiRunner* runner) {
    if (!runner) return;
    runner->cursor = 0;
    runner->tag_to_entity.clear();
    runner->pending_spawn_tags.clear();
    runner->deferred_events.clear();
    runner->bound_entities.clear();
}

void ai_runner_step_tick(
    AiRunner* runner,
    lockstep::Tick next_tick,
    const lockstep::Frame* cur_frame,
    std::vector<lockstep::CmdPacket>* out_cmds)
{
    if (!out_cmds) return;
    out_cmds->clear();
    if (!runner) return;

    // Bind entities spawned on the previous tick in spawn order; drop any failed-spawn tags
    // so an invalid/rejected spawn never shifts future tag bindings or deadlocks orders.
    if (!runner->pending_spawn_tags.empty()) {
        if (cur_frame) {
            size_t bound_count = 0;
            lockstep::frame_each_const<UnitMetaComp>(
                cur_frame,
                [&](lockstep::Entity e, const UnitMetaComp&) {
                    if (bound_count >= runner->pending_spawn_tags.size()) return;
                    if (runner->bound_entities.find(e.raw) != runner->bound_entities.end()) return;
                    const uint32_t tag = runner->pending_spawn_tags[bound_count++];
                    runner->tag_to_entity[tag] = e;
                    runner->bound_entities.insert(e.raw);
                });
        }
        runner->pending_spawn_tags.clear();
    }

    // Drain events deferred from previous ticks (orders whose target unit just spawned).
    if (!runner->deferred_events.empty()) {
        std::vector<AiEvent> prev_deferred;
        prev_deferred.swap(runner->deferred_events);
        for (size_t i = 0; i < prev_deferred.size(); ++i) {
            const AiEvent& ev = prev_deferred[i];
            if (out_cmds->size() >= lockstep::kMaxCmdsPerTickMessage) {
                runner->deferred_events.insert(
                    runner->deferred_events.end(),
                    prev_deferred.begin() + static_cast<std::ptrdiff_t>(i),
                    prev_deferred.end());
                break;
            }
            const auto it = runner->tag_to_entity.find(ev.unit_tag);
            if (it != runner->tag_to_entity.end()) {
                emit_unit_order(ev, it->second, out_cmds);
            }
        }
    }

    const auto& events = runner->script.events;
    while (runner->cursor < events.size() &&
           events[runner->cursor].tick <= next_tick &&
           out_cmds->size() < lockstep::kMaxCmdsPerTickMessage)
    {
        const AiEvent& ev = events[runner->cursor++];

        if (ev.kind == AiEventKind::SpawnUnit) {
            CmdSpawnUnit cmd{};
            cmd.unit_def_id = ev.unit_def_id;
            cmd.owner_slot  = ev.team;
            cmd.x           = ev.x;
            cmd.z           = ev.z;
            lockstep::CmdPacket pkt = lockstep::cmd_pack(kCmdSpawnUnit, cmd);
            pkt.player_id           = ev.team;
            out_cmds->push_back(pkt);
            runner->pending_spawn_tags.push_back(ev.unit_tag);
            continue;
        }

        const auto it = runner->tag_to_entity.find(ev.unit_tag);
        if (it == runner->tag_to_entity.end()) {
            // Defer only this event if its spawn is in-flight this tick; keep scanning bound orders.
            if (is_pending_tag(runner->pending_spawn_tags, ev.unit_tag)) {
                runner->deferred_events.push_back(ev);
            }
            continue;
        }

        emit_unit_order(ev, it->second, out_cmds);
    }
}

} // namespace game
