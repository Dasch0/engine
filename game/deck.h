#pragma once

#include "sim/movement.h"
#include "sim/sensors.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace game {

struct UnitDef {
    uint16_t           id              = 0;
    const char*        key             = "";
    const char*        label           = "";
    float              sphere_radius_m = 4.5f;
    rts::AirMoverSpec  air             = rts::air_mover_default_helicopter();
    rts::SignatureComp signature       = {};
    rts::SensorComp    sensors         = {};
};

struct Deck {
    std::string           name;
    std::vector<uint16_t> unit_ids; // Unlimited quantity per unit entry
};

std::span<const UnitDef> unit_catalog();
const UnitDef*           unit_find(uint16_t id);
const UnitDef*           unit_find_by_key(const std::string& key);
Deck                     deck_default();

bool deck_contains(const Deck& d, uint16_t unit_id);
void deck_toggle_unit(Deck* d, uint16_t unit_id);

void decks_load_all(const std::string& decks_dir, std::vector<Deck>* out);
bool deck_save(const std::string& decks_dir, const Deck& d);
bool deck_delete(const std::string& decks_dir, const std::string& name);

} // namespace game
