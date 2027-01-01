#include "deck.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace game {

namespace {

float cos_deg(float deg) {
    return std::cos(deg * 0.01745329252f);
}

std::vector<UnitDef> build_catalog() {
    rts::AirMoverSpec scout = rts::air_mover_default_helicopter();
    scout.high_max_speed_mps = 108.0;
    scout.low_max_speed_mps  = 34.0;
    scout.high_accel_mps2    = 32.0;
    scout.low_accel_mps2     = 18.0;
    scout.high_yaw_rate_rps  = 1.35;
    scout.low_yaw_rate_rps   = 2.10;
    scout.yaw_accel_rps2     = 3.40;
    scout.spool_tau_s        = 0.35;

    rts::SignatureComp scout_sig{0.65f, 0.70f, 0.60f, 1.40f};
    rts::SensorComp    scout_sen{};
    scout_sen.slot_count = 3;
    scout_sen.slots[0]   = {rts::SensorKind::Optical,     1, {}, 1100.0f, cos_deg(45.0f), 1.0f};
    scout_sen.slots[1]   = {rts::SensorKind::ActiveRadar, 1, {}, 2000.0f, -1.0f,          1.0f};
    scout_sen.slots[2]   = {rts::SensorKind::PassiveRwr,  1, {}, 2600.0f, -1.0f,          1.0f};

    rts::AirMoverSpec  assault = rts::air_mover_default_helicopter();
    rts::SignatureComp assault_sig{1.00f, 1.00f, 1.00f, 1.80f};
    rts::SensorComp    assault_sen{};
    assault_sen.slot_count = 3;
    assault_sen.slots[0]   = {rts::SensorKind::Optical,     1, {},  800.0f, cos_deg(35.0f), 1.0f};
    assault_sen.slots[1]   = {rts::SensorKind::ActiveRadar, 1, {}, 1700.0f, cos_deg(40.0f), 1.0f};
    assault_sen.slots[2]   = {rts::SensorKind::PassiveRwr,  1, {}, 2200.0f, -1.0f,          1.0f};

    rts::AirMoverSpec heavy = rts::air_mover_default_helicopter();
    heavy.high_max_speed_mps = 74.0;
    heavy.low_max_speed_mps  = 22.0;
    heavy.high_accel_mps2    = 18.0;
    heavy.low_accel_mps2     = 10.0;
    heavy.high_decel_mps2    = 22.0;
    heavy.high_yaw_rate_rps  = 0.80;
    heavy.low_yaw_rate_rps   = 1.25;
    heavy.yaw_accel_rps2     = 1.75;
    heavy.spool_tau_s        = 0.65;
    heavy.lateral_drag       = 1.05;
    heavy.max_roll_rad       = 0.44;

    rts::SignatureComp heavy_sig{1.45f, 1.55f, 1.65f, 1.20f};
    rts::SensorComp    heavy_sen{};
    heavy_sen.slot_count = 2;
    heavy_sen.slots[0]   = {rts::SensorKind::Optical,    1, {},  650.0f, cos_deg(30.0f), 1.0f};
    heavy_sen.slots[1]   = {rts::SensorKind::PassiveRwr, 1, {}, 1800.0f, -1.0f,          1.0f};

    return {
        { 0, "scout_heli",   "Scout Heli",   3.5f, scout,   scout_sig,   scout_sen   },
        { 1, "assault_heli", "Assault Heli", 4.5f, assault, assault_sig, assault_sen },
        { 2, "heavy_heli",   "Heavy Heli",   6.0f, heavy,   heavy_sig,   heavy_sen   },
    };
}

std::string sanitize_filename(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == ' ') {
            out.push_back(c);
        }
    }
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && out.back()  == ' ') out.pop_back();
    if (out.empty()) out = "Deck";
    return out;
}

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

} // namespace

std::span<const UnitDef> unit_catalog() {
    static const std::vector<UnitDef> kCatalog = build_catalog();
    return kCatalog;
}

const UnitDef* unit_find(uint16_t id) {
    auto cat = unit_catalog();
    for (const auto& u : cat) {
        if (u.id == id) return &u;
    }
    return nullptr;
}

const UnitDef* unit_find_by_key(const std::string& key) {
    auto cat = unit_catalog();
    for (const auto& u : cat) {
        if (key == u.key) return &u;
    }
    return nullptr;
}

Deck deck_default() {
    Deck d{};
    d.name = "Default";
    for (const auto& u : unit_catalog()) d.unit_ids.push_back(u.id);
    return d;
}

bool deck_contains(const Deck& d, uint16_t unit_id) {
    return std::find(d.unit_ids.begin(), d.unit_ids.end(), unit_id) != d.unit_ids.end();
}

void deck_toggle_unit(Deck* d, uint16_t unit_id) {
    if (!d) return;
    auto it = std::find(d->unit_ids.begin(), d->unit_ids.end(), unit_id);
    if (it != d->unit_ids.end()) d->unit_ids.erase(it);
    else                         d->unit_ids.push_back(unit_id);
}

void decks_load_all(const std::string& decks_dir, std::vector<Deck>* out) {
    namespace fs = std::filesystem;
    if (!out) return;
    out->clear();

    std::error_code ec;
    fs::create_directories(decks_dir, ec);

    if (fs::is_directory(decks_dir, ec)) {
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(decks_dir, ec)) {
            if (entry.is_regular_file() && entry.path().extension() == ".deck") {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());

        for (const auto& p : files) {
            std::ifstream in(p);
            if (!in) continue;
            Deck d{};
            d.name = p.stem().string();
            std::string line;
            while (std::getline(in, line)) {
                line = trim(line);
                if (line.empty() || line[0] == '#') continue;
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                std::string k = trim(line.substr(0, eq));
                std::string v = trim(line.substr(eq + 1));
                if (k == "name" && !v.empty()) {
                    d.name = v;
                } else if (k == "unit") {
                    if (const UnitDef* u = unit_find_by_key(v)) {
                        if (!deck_contains(d, u->id)) d.unit_ids.push_back(u->id);
                    }
                }
            }
            out->push_back(std::move(d));
        }
    }

    if (out->empty()) {
        Deck def{};
        def.name = "Default";
        for (const auto& u : unit_catalog()) def.unit_ids.push_back(u.id);
        deck_save(decks_dir, def);
        out->push_back(std::move(def));
    }
}

bool deck_save(const std::string& decks_dir, const Deck& d) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(decks_dir, ec);

    std::string fname = sanitize_filename(d.name);
    fs::path path = fs::path(decks_dir) / (fname + ".deck");
    std::ofstream out(path);
    if (!out) return false;

    out << "name = " << fname << "\n";
    for (uint16_t uid : d.unit_ids) {
        if (const UnitDef* u = unit_find(uid)) {
            out << "unit = " << u->key << "\n";
        }
    }
    return true;
}

bool deck_delete(const std::string& decks_dir, const std::string& name) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path path = fs::path(decks_dir) / (sanitize_filename(name) + ".deck");
    return fs::remove(path, ec);
}

} // namespace game
