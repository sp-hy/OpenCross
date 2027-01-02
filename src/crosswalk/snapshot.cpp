#include "crosswalk/snapshot.h"

#include <algorithm>
#include <cmath>
#include <sstream>

#include "crosswalk/json_escape.h"

namespace oc::crosswalk {
namespace {

void append_capabilities(std::ostringstream& out, const std::vector<std::string>& caps) {
  out << '[';
  for (size_t i = 0; i < caps.size(); ++i) {
    if (i) out << ',';
    out << '"' << json_escape(caps[i]) << '"';
  }
  out << ']';
}

void append_string_array(std::ostringstream& out, const std::vector<std::string>& values) {
  out << '[';
  for (size_t i = 0; i < values.size(); ++i) {
    if (i) out << ',';
    out << '"' << json_escape(values[i]) << '"';
  }
  out << ']';
}

void append_int_array(std::ostringstream& out, const std::vector<int>& values) {
  out << '[';
  for (size_t i = 0; i < values.size(); ++i) {
    if (i) out << ',';
    out << values[i];
  }
  out << ']';
}

void append_stats(std::ostringstream& out, const StatsSnap& stats) {
  out << '{'
      << "\"atk\":" << stats.atk << ','
      << "\"def\":" << stats.def << ','
      << "\"hit\":" << stats.hit << ','
      << "\"evd\":" << stats.evd << ','
      << "\"mag\":" << stats.mag << ','
      << "\"mdef\":" << stats.mdef
      << '}';
}

void append_nullable_string(std::ostringstream& out, const std::string& value) {
  if (value.empty()) out << "null";
  else out << '"' << json_escape(value) << '"';
}

void append_equipment(std::ostringstream& out, const EquipmentSnap& equipment) {
  out << '{'
      << "\"weapon\":" << equipment.weapon << ','
      << "\"weaponName\":";
  append_nullable_string(out, equipment.weapon_name);
  out << ','
      << "\"armour\":" << equipment.armour << ','
      << "\"armourName\":";
  append_nullable_string(out, equipment.armour_name);
  out << ','
      << "\"accessories\":[" << equipment.accessories[0] << ',' << equipment.accessories[1] << ',' << equipment.accessories[2] << "],"
      << "\"accessoryNames\":[";
  for (int i = 0; i < 3; ++i) {
    if (i) out << ',';
    append_nullable_string(out, equipment.accessory_names[i]);
  }
  out << "]}";
}

void append_grid_cells(std::ostringstream& out, const std::vector<GridCellSnap>& cells) {
  out << '[';
  for (size_t i = 0; i < cells.size(); ++i) {
    const GridCellSnap& grid_cell = cells[i];
    if (i) out << ',';
    out << '{'
        << "\"row\":" << grid_cell.row << ','
        << "\"col\":" << grid_cell.col << ','
        << "\"elementId\":" << grid_cell.element_id << ','
        << "\"qty\":" << grid_cell.qty << ','
        << "\"locked\":" << (grid_cell.locked ? "true" : "false") << ','
        << "\"used\":" << (grid_cell.used ? "true" : "false") << ','
        << "\"greyed\":" << (grid_cell.greyed ? "true" : "false") << ','
        << "\"name\":";
    append_nullable_string(out, grid_cell.name);
    out << ','
        << "\"baseName\":";
    append_nullable_string(out, grid_cell.base_name);
    out << ','
        << "\"colourIndex\":" << grid_cell.colour_index << ','
        << "\"colour\":\"" << json_escape(grid_cell.colour) << "\","
        << "\"levelDelta\":" << grid_cell.level_delta << ','
        << "\"kind\":\"" << json_escape(grid_cell.kind.empty() ? "other" : grid_cell.kind) << '"'
        << '}';
  }
  out << ']';
}

void append_stock_item(std::ostringstream& out, const StockItemSnap& stock_item) {
  out << '{'
      << "\"id\":" << stock_item.id << ','
      << "\"qty\":" << stock_item.qty << ','
      << "\"name\":";
  append_nullable_string(out, stock_item.name);
  out << ','
      << "\"colourIndex\":" << stock_item.colour_index << ','
      << "\"colour\":\"" << json_escape(stock_item.colour) << "\","
      << "\"kind\":\"" << json_escape(stock_item.kind.empty() ? "other" : stock_item.kind) << '"';
  if (stock_item.equip_lo >= 0 || stock_item.equip_hi >= 0) {
    out << ",\"equipLo\":" << stock_item.equip_lo << ",\"equipHi\":" << stock_item.equip_hi;
  }
  if (!stock_item.desc.empty()) out << ",\"desc\":\"" << json_escape(stock_item.desc) << '"';
  if (stock_item.power >= 0) out << ",\"power\":" << stock_item.power;
  if (stock_item.mag >= 0) out << ",\"mag\":" << stock_item.mag;
  if (stock_item.acc >= 0) out << ",\"acc\":" << stock_item.acc;
  if (stock_item.flags >= 0) out << ",\"flags\":" << stock_item.flags;
  if (stock_item.native_level >= 0) out << ",\"nativeLevel\":" << stock_item.native_level;
  if (stock_item.window_byte >= 0) out << ",\"windowByte\":" << stock_item.window_byte;
  out << '}';
}

void append_roster_member(std::ostringstream& out, const RosterMemberSnap& roster_member) {
  out << '{'
      << "\"charId\":" << roster_member.char_id << ','
      << "\"name\":\"" << json_escape(roster_member.name) << "\","
      << "\"hp\":" << roster_member.hp << ','
      << "\"maxHp\":" << roster_member.max_hp;
  if (roster_member.stats) {
    out << ",\"stats\":";
    append_stats(out, *roster_member.stats);
  }
  if (roster_member.base_stats) {
    out << ",\"baseStats\":";
    append_stats(out, *roster_member.base_stats);
  }
  if (roster_member.stamina_recovery) out << ",\"staminaRecovery\":" << *roster_member.stamina_recovery;
  if (roster_member.innate_colour) out << ",\"innateColour\":" << *roster_member.innate_colour;
  if (roster_member.innate_colour_index) out << ",\"innateColourIndex\":" << *roster_member.innate_colour_index;
  if (!roster_member.innate_colour_name.empty()) out << ",\"innateColourName\":\"" << json_escape(roster_member.innate_colour_name) << '"';
  if (roster_member.equipment) {
    out << ",\"equipment\":";
    append_equipment(out, *roster_member.equipment);
  }
  if (!roster_member.grid.empty()) {
    out << ",\"grid\":";
    append_grid_cells(out, roster_member.grid);
  }
  out << ",\"statusPersist\":";
  append_string_array(out, roster_member.status_persist);
  if (roster_member.model_id) out << ",\"modelId\":" << *roster_member.model_id;
  if (!roster_member.profile.empty()) {
    out << ",\"profile\":";
    append_string_array(out, roster_member.profile);
  }
  out << '}';
}

void append_party_member(std::ostringstream& out, const PartyMemberSnap& party_member) {
  out << '{'
      << "\"slot\":" << party_member.slot << ','
      << "\"charId\":" << party_member.char_id << ','
      << "\"name\":\"" << json_escape(party_member.name) << "\","
      << "\"hp\":" << party_member.hp << ','
      << "\"maxHp\":" << party_member.max_hp;
  if (party_member.stats) {
    out << ",\"stats\":";
    append_stats(out, *party_member.stats);
  }
  if (party_member.base_stats) {
    out << ",\"baseStats\":";
    append_stats(out, *party_member.base_stats);
  }
  if (party_member.stamina_recovery) out << ",\"staminaRecovery\":" << *party_member.stamina_recovery;
  if (party_member.innate_colour) out << ",\"innateColour\":" << *party_member.innate_colour;
  if (party_member.innate_colour_index) out << ",\"innateColourIndex\":" << *party_member.innate_colour_index;
  if (!party_member.innate_colour_name.empty()) out << ",\"innateColourName\":\"" << json_escape(party_member.innate_colour_name) << '"';
  if (party_member.equipment) {
    out << ",\"equipment\":";
    append_equipment(out, *party_member.equipment);
  }
  if (!party_member.grid.empty()) {
    out << ",\"grid\":";
    append_grid_cells(out, party_member.grid);
  }
  out << ",\"statusPersist\":";
  append_string_array(out, party_member.status_persist);
  if (party_member.model_id) out << ",\"modelId\":" << *party_member.model_id;
  if (!party_member.profile.empty()) {
    out << ",\"profile\":";
    append_string_array(out, party_member.profile);
  }
  out << '}';
}

void append_battle_unit(std::ostringstream& out, const BattleUnitSnap& u) {
  out << '{'
      << "\"index\":" << u.index << ','
      << "\"present\":" << (u.present ? "true" : "false") << ','
      << "\"pc\":" << (u.pc ? "true" : "false") << ','
      << "\"srcId\":" << u.src_id << ','
      << "\"name\":\"" << json_escape(u.name) << "\","
      << "\"hp\":" << u.hp << ','
      << "\"maxHp\":" << u.max_hp << ','
      << "\"stats\":";
  append_stats(out, u.stats);
  out << ','
      << "\"stamina\":" << u.stamina << ','
      << "\"gauge\":" << u.gauge << ','
      << "\"gaugeMax\":" << u.gauge_max << ','
      << "\"countdown\":" << u.countdown << ','
      << "\"status\":";
  append_string_array(out, u.status);
  out << ','
      << "\"innate\":" << u.innate << ','
      << "\"innateColourIndex\":" << u.innate_colour_index << ','
      << "\"innateColourName\":\"" << json_escape(u.innate_colour_name) << "\","
      << "\"guard\":" << (u.guard ? "true" : "false");
  if (u.form) out << ",\"form\":" << *u.form;
  else out << ",\"form\":null";
  if (!u.grid.empty()) {
    out << ",\"grid\":";
    append_grid_cells(out, u.grid);
  }
  out << ",\"hpShown\":" << (u.hp_shown ? "true" : "false")
      << ",\"previouslyDefeated\":" << (u.previously_defeated ? "true" : "false")
      << ",\"homeX\":" << u.home_x
      << ",\"letter\":" << u.letter
      << ",\"sex\":" << u.sex
      << ",\"gender\":" << (u.sex == 2 ? "\"f\"" : (u.sex == 1 ? "\"m\"" : "null"))
      << ",\"hidden\":" << (u.hidden ? "true" : "false")
      << ",\"hpFloatVisible\":" << (u.hp_float_visible ? "true" : "false");
  // In-game bestiary card fields (Foe Info). No wiki Strategy.
  out << ",\"bestiaryMet\":" << (u.bestiary_met ? "true" : "false")
      << ",\"bestiaryDefeated\":" << (u.bestiary_defeated ? "true" : "false")
      << ",\"bestiaryMaxHp\":" << u.bestiary_max_hp
      << ",\"bestiaryGold\":" << u.bestiary_gold
      << ",\"bestiaryStatsKnown\":" << (u.bestiary_stats_known ? "true" : "false")
      << ",\"bestiaryStats\":";
  append_stats(out, u.bestiary_stats);
  out << ",\"drop\":\"" << json_escape(u.drop) << '"'
      << ",\"rareDrop\":\"" << json_escape(u.rare_drop) << '"'
      << ",\"steal\":\"" << json_escape(u.steal) << '"'
      << ",\"rareSteal\":\"" << json_escape(u.rare_steal) << '"'
      << ",\"dropKnown\":" << (u.drop_known ? "true" : "false")
      << ",\"rareDropKnown\":" << (u.rare_drop_known ? "true" : "false")
      << ",\"stealKnown\":" << (u.steal_known ? "true" : "false")
      << ",\"rareStealKnown\":" << (u.rare_steal_known ? "true" : "false")
      << ",\"weakStatus\":\"" << json_escape(u.weak_status) << '"'
      << ",\"weakStatusKnown\":" << (u.weak_status_known ? "true" : "false")
      << ",\"doppelgang\":" << u.doppelgang
      << ",\"locationsKnown\":" << (u.locations_known ? "true" : "false")
      << ",\"locations\":";
  append_string_array(out, u.locations);
  out << '}';
}

}  // namespace

std::string snapshot_json(const CompanionSnapshot& snap) {
  std::ostringstream out;
  out << '{'
      << "\"protocolVersion\":" << snap.protocol_version << ','
      << "\"engineVersion\":" << (snap.engine_version.empty() ? "null" : ('"' + json_escape(snap.engine_version) + '"')) << ','
      << "\"engineCommit\":" << (snap.engine_commit.empty() ? "null" : ('"' + json_escape(snap.engine_commit) + '"')) << ','
      << "\"sequence\":" << snap.sequence << ',';
  if (snap.sim_ticks) out << "\"simTicks\":" << *snap.sim_ticks << ',';
  else out << "\"simTicks\":null,";
  out << "\"capabilities\":";
  append_capabilities(out, snap.capabilities);
  bool commands = false;
  for (const std::string& cap : snap.capabilities) {
    if (cap.rfind("commands.", 0) == 0) {
      commands = true;
      break;
    }
  }
  out << ','
      << "\"commands\":" << (commands ? "true" : "false") << ','
      << "\"mode\":\"" << json_escape(snap.mode) << "\","
      << "\"health\":\"" << health_name(snap.health) << "\","
      << "\"elementSymbols\":" << (snap.element_symbols ? "true" : "false");
  if (!snap.language.empty()) out << ",\"language\":\"" << json_escape(snap.language) << '"';

  if (snap.location) {
    const LocationSnap& loc = *snap.location;
    out << ",\"location\":{"
        << "\"roomId\":" << loc.room_id << ','
        << "\"prevRoomId\":" << loc.prev_room_id << ','
        << "\"roomStem\":" << (loc.room_stem.empty() ? "null" : ('"' + json_escape(loc.room_stem) + '"')) << ','
        << "\"scenario\":" << loc.scenario << ','
        << "\"locationName\":" << (loc.location_name.empty() ? "null" : ('"' + json_escape(loc.location_name) + '"')) << ','
        << "\"locationName2\":" << (loc.location_name2.empty() ? "null" : ('"' + json_escape(loc.location_name2) + '"')) << ','
        << "\"mapName\":" << (loc.map_name.empty() ? "null" : ('"' + json_escape(loc.map_name) + '"'));
    if (loc.home_world) out << ",\"homeWorld\":" << (*loc.home_world ? "true" : "false");
    if (loc.world_labels_unlocked) out << ",\"worldLabelsUnlocked\":" << (*loc.world_labels_unlocked ? "true" : "false");
    out << '}';
  }

  if (snap.ng_plus) out << ",\"ngPlus\":" << (*snap.ng_plus ? "true" : "false");

  if (!snap.party_members.empty() || snap.gold || snap.play_seconds || snap.stars || snap.stars_total || !snap.key_items.empty() ||
      !snap.roster.empty() || !snap.element_stock.empty() || !snap.item_stock.empty()) {
    out << ",\"party\":{";
    out << "\"members\":[";
    for (size_t i = 0; i < snap.party_members.size(); ++i) {
      if (i) out << ',';
      append_party_member(out, snap.party_members[i]);
    }
    out << ']';
    if (snap.gold) out << ",\"gold\":" << *snap.gold;
    if (snap.stars) out << ",\"stars\":" << *snap.stars;
    if (snap.stars_total) out << ",\"starsTotal\":" << *snap.stars_total;
    if (snap.play_seconds) out << ",\"playSeconds\":" << *snap.play_seconds;
    if (!snap.key_items.empty()) {
      out << ",\"keyItems\":";
      append_int_array(out, snap.key_items);
    }
    if (!snap.key_item_details.empty()) {
      out << ",\"keyItemDetails\":[";
      for (size_t i = 0; i < snap.key_item_details.size(); ++i) {
        if (i) out << ',';
        append_stock_item(out, snap.key_item_details[i]);
      }
      out << ']';
    }
    if (!snap.roster.empty()) {
      out << ",\"roster\":[";
      for (size_t i = 0; i < snap.roster.size(); ++i) {
        if (i) out << ',';
        append_roster_member(out, snap.roster[i]);
      }
      out << ']';
    }
    if (!snap.element_stock.empty()) {
      out << ",\"elementStock\":[";
      for (size_t i = 0; i < snap.element_stock.size(); ++i) {
        if (i) out << ',';
        append_stock_item(out, snap.element_stock[i]);
      }
      out << ']';
    }
    if (!snap.item_stock.empty()) {
      out << ",\"itemStock\":[";
      for (size_t i = 0; i < snap.item_stock.size(); ++i) {
        if (i) out << ',';
        append_stock_item(out, snap.item_stock[i]);
      }
      out << ']';
    }
    out << '}';
  }

  if (snap.battle) {
    const BattleSnap& b = *snap.battle;
    out << ",\"battle\":{"
        << "\"sceneId\":" << b.scene_id << ','
        << "\"outcome\":\"" << json_escape(b.outcome) << "\"";
    if (b.versus) out << ",\"versus\":" << (*b.versus ? "true" : "false");
    else out << ",\"versus\":null";
    if (b.turn_side) out << ",\"turnSide\":\"" << json_escape(*b.turn_side) << '"';
    else out << ",\"turnSide\":null";
    if (b.acting_side) out << ",\"actingSide\":\"" << json_escape(*b.acting_side) << '"';
    else out << ",\"actingSide\":null";
    out << ",\"activeIndex\":" << b.active_index;
    out << ",\"units\":[";
    for (size_t i = 0; i < b.units.size(); ++i) {
      if (i) out << ',';
      append_battle_unit(out, b.units[i]);
    }
    out << "],\"partyGridsLive\":[";
    for (size_t i = 0; i < b.party_grids_live.size(); ++i) {
      if (i) out << ',';
      append_grid_cells(out, b.party_grids_live[i]);
    }
    out << "],\"growth\":{"
        << "\"stars\":" << b.growth.stars << ','
        << "\"progress\":" << b.growth.progress << ','
        << "\"counter\":" << b.growth.counter
        << '}';
    if (!b.backdrop_url.empty()) out << ",\"backdropUrl\":\"" << json_escape(b.backdrop_url) << '"';
    if (!b.field_backdrop_url.empty()) out << ",\"fieldBackdropUrl\":\"" << json_escape(b.field_backdrop_url) << '"';
    if (!b.cast_fx.empty() || !b.cast_name.empty()) {
      out << ",\"castFx\":\"" << json_escape(b.cast_fx) << '"';
      out << ",\"castName\":\"" << json_escape(b.cast_name) << '"';
      out << ",\"castColour\":" << b.cast_colour;
      out << ",\"castElementId\":" << b.cast_element_id;
      out << ",\"castEnemy\":" << (b.cast_enemy ? "true" : "false");
    }
    if (!b.enemy_hp_mode.empty()) out << ",\"enemyHpMode\":\"" << json_escape(b.enemy_hp_mode) << '"';
    out << ",\"enemyHpNumbers\":" << (b.enemy_hp_numbers ? "true" : "false");
    if (b.menu && (b.menu->state != "none" || !b.menu->hit_meter_picks.empty())) {
      const BattleMenuSnap& battle_menu = *b.menu;
      auto strs = [&](const char* key, const std::vector<std::string>& v) {
        out << ",\"" << key << "\":[";
        for (size_t i = 0; i < v.size(); ++i) out << (i ? "," : "") << '"' << json_escape(v[i]) << '"';
        out << ']';
      };
      auto ints = [&](const char* key, const std::vector<int>& v) {
        out << ",\"" << key << "\":[";
        for (size_t i = 0; i < v.size(); ++i) out << (i ? "," : "") << v[i];
        out << ']';
      };
      out << ",\"menu\":{\"state\":\"" << json_escape(battle_menu.state) << "\",\"pc\":" << battle_menu.pc << ",\"cursor\":" << battle_menu.cursor;
      strs("rows", battle_menu.rows);
      ints("rowDim", battle_menu.row_dim);
      out << ",\"targetMode\":\"" << json_escape(battle_menu.target_mode) << "\",\"target\":" << battle_menu.target;
      ints("targets", battle_menu.targets);
      out << ",\"pending\":\"" << json_escape(battle_menu.pending) << "\",\"pendingCell\":" << battle_menu.pending_cell;
      out << ",\"hitPct\":[" << battle_menu.hit_pct[0] << ',' << battle_menu.hit_pct[1] << ',' << battle_menu.hit_pct[2] << ']';
      out << ",\"hitDim\":[" << battle_menu.hit_dim[0] << ',' << battle_menu.hit_dim[1] << ',' << battle_menu.hit_dim[2] << ']';
      out << ",\"hitYellow\":[" << battle_menu.hit_yellow[0] << ',' << battle_menu.hit_yellow[1] << ',' << battle_menu.hit_yellow[2] << ']';
      out << ",\"hitRows\":" << battle_menu.hit_rows << ",\"hitElementDim\":" << (battle_menu.hit_element_dim ? "true" : "false")
          << ",\"hitSwapDim\":" << (battle_menu.hit_swap_dim ? "true" : "false");
      ints("hitMeterPicks", battle_menu.hit_meter_picks);
      out << ",\"hitMeterDone\":" << battle_menu.hit_meter_done;
      strs("cellModes", battle_menu.cell_modes);
      out << ",\"swap\":[";
      for (size_t i = 0; i < battle_menu.swap.size(); ++i) {
        const BattleMenuSwapSnap& battle_menu_swap = battle_menu.swap[i];
        out << (i ? "," : "") << "{\"charId\":" << battle_menu_swap.char_id << ",\"name\":\"" << json_escape(battle_menu_swap.name) << "\",\"hp\":" << battle_menu_swap.hp
            << ",\"maxHp\":" << battle_menu_swap.max_hp << ",\"colourIndex\":" << battle_menu_swap.colour_index << '}';
      }
      out << "],\"swapCursor\":" << battle_menu.swap_cursor << '}';
    }
    out << '}';
  } else {
    out << ",\"battle\":null";
  }

  if (snap.field_effect) {
    const FieldEffectSnap& fe = *snap.field_effect;
    out << ",\"fieldEffect\":{"
        << "\"ring\":[" << fe.ring[0] << ',' << fe.ring[1] << ',' << fe.ring[2] << "],"
        << "\"ringNames\":[\"" << json_escape(fe.ring_names[0]) << "\",\"" << json_escape(fe.ring_names[1]) << "\",\""
        << json_escape(fe.ring_names[2]) << "\"],"
        << "\"colourRowShown\":" << (fe.colour_row_shown ? "true" : "false") << ','
        << "\"summonStarsLeft\":" << fe.summon_stars_left << ','
        << "\"powerMod\":" << fe.power_mod;
    if (fe.power_mod == 1)
      out << ",\"powerModName\":\"diminish\"";
    else if (fe.power_mod == 2)
      out << ",\"powerModName\":\"magnify\"";
    out << '}';
  } else {
    out << ",\"fieldEffect\":null";
  }

  if (snap.results) {
    const ResultsSnap& r = *snap.results;
    auto append_results_member = [&](const ResultsMemberSnap& results_member) {
      out << '{'
          << "\"slot\":" << results_member.slot << ','
          << "\"charId\":" << results_member.char_id << ','
          << "\"name\":\"" << json_escape(results_member.name) << "\","
          << "\"present\":" << (results_member.present ? "true" : "false") << ','
          << "\"active\":" << (results_member.active ? "true" : "false") << ','
          << "\"ko\":" << (results_member.ko ? "true" : "false") << ','
          << "\"hasGain\":" << (results_member.has_gain ? "true" : "false") << ','
          << "\"hp\":" << results_member.hp << ','
          << "\"maxHp\":" << results_member.max_hp << ','
          << "\"stats\":[" << results_member.stats[0] << ',' << results_member.stats[1] << ',' << results_member.stats[2] << ',' << results_member.stats[3] << ','
          << results_member.stats[4] << ',' << results_member.stats[5] << ',' << results_member.stats[6] << "],"
          << "\"gains\":[" << results_member.gains[0] << ',' << results_member.gains[1] << ',' << results_member.gains[2] << ',' << results_member.gains[3] << ','
          << results_member.gains[4] << ',' << results_member.gains[5] << ',' << results_member.gains[6] << ']'
          << '}';
    };
    auto append_heal = [&](const ResultsHealSnap& h) {
      out << '{'
          << "\"id\":" << h.id << ','
          << "\"count\":" << h.count << ','
          << "\"name\":\"" << json_escape(h.name) << "\","
          << "\"colourIndex\":" << h.colour_index << ','
          << "\"colour\":\"" << json_escape(h.colour) << '"'
          << '}';
    };
    out << ",\"results\":{"
        << "\"screen\":\"" << json_escape(r.screen) << "\","
        << "\"phase\":\"" << json_escape(r.phase) << "\","
        << "\"gold\":" << r.gold << ','
        << "\"starUp\":" << (r.star_up ? "true" : "false") << ','
        << "\"starPage\":" << (r.star_page ? "true" : "false") << ','
        << "\"star\":" << r.star << ','
        << "\"counter\":" << r.counter << ','
        << "\"cur\":" << r.cur << ','
        << "\"healCursor\":" << r.heal_cursor << ','
        << "\"gainList\":[";
    for (size_t i = 0; i < r.gain_list.size(); ++i) {
      if (i) out << ',';
      out << r.gain_list[i];
    }
    out << "],\"active\":[";
    for (size_t i = 0; i < r.active.size(); ++i) {
      if (i) out << ',';
      append_results_member(r.active[i]);
    }
    out << "],\"inactive\":[";
    for (size_t i = 0; i < r.inactive.size(); ++i) {
      if (i) out << ',';
      append_results_member(r.inactive[i]);
    }
    out << "],\"drops\":[";
    for (size_t i = 0; i < r.drops.size(); ++i) {
      if (i) out << ',';
      const ResultsDropSnap& results_drop = r.drops[i];
      out << '{'
          << "\"element\":" << (results_drop.element ? "true" : "false") << ','
          << "\"id\":" << results_drop.id << ','
          << "\"colourIndex\":" << results_drop.colour_index << ','
          << "\"colour\":\"" << json_escape(results_drop.colour) << "\","
          << "\"name\":\"" << json_escape(results_drop.name) << "\","
          << "\"kind\":\"" << json_escape(results_drop.kind) << '"'
          << '}';
    }
    out << "],\"healers\":[";
    for (size_t i = 0; i < r.healers.size(); ++i) {
      if (i) out << ',';
      append_heal(r.healers[i]);
    }
    out << "],\"used\":[";
    for (size_t i = 0; i < r.used.size(); ++i) {
      if (i) out << ',';
      append_heal(r.used[i]);
    }
    out << ']';
    if (!r.header_url.empty()) out << ",\"headerUrl\":\"" << json_escape(r.header_url) << '"';
    out << '}';
  } else {
    out << ",\"results\":null";
  }

  if (snap.options) out << ",\"options\":" << *snap.options;
  if (snap.window_skin) out << ",\"windowSkin\":" << *snap.window_skin;
  if (snap.window_frames) out << ",\"windowFrames\":" << *snap.window_frames;
  if (!snap.key_item_order.empty()) {
    out << ",\"keyItemOrder\":";
    append_int_array(out, snap.key_item_order);
  }
  if (snap.party_swap_enabled || snap.has_tele_porter || snap.party_swap_reserve || !snap.reserve_char_ids.empty() || snap.party_swap_blocked) {
    out << ",\"partySwap\":{";
    bool first = true;
    auto bit = [&](const char* key, const std::optional<bool>& v) {
      if (!v) return;
      if (!first) out << ',';
      first = false;
      out << '"' << key << "\":" << (*v ? "true" : "false");
    };
    bit("enabled", snap.party_swap_enabled);
    bit("hasTelePorter", snap.has_tele_porter);
    if (snap.party_swap_reserve) {
      if (!first) out << ',';
      first = false;
      out << "\"reserve\":" << *snap.party_swap_reserve;
    }
    if (snap.party_swap_blocked && !snap.party_swap_blocked->empty()) {
      if (!first) out << ',';
      first = false;
      out << "\"blocked\":\"" << json_escape(*snap.party_swap_blocked) << '"';
    }
    if (!snap.reserve_char_ids.empty()) {
      if (!first) out << ',';
      out << "\"reserveIds\":";
      append_int_array(out, snap.reserve_char_ids);
    }
    out << '}';
  }
  // Always emit cheats when mirrors are set (incl. all-false) so companion toggles stay in sync.
  if (snap.cheat_no_encounters.has_value() || snap.cheat_battle_boost.has_value() || snap.cheat_auto_battle.has_value() ||
      snap.cheat_god_mode.has_value() || snap.cheat_max_stamina.has_value() || snap.cheat_free_elements.has_value() ||
      snap.cheat_no_clip.has_value() || snap.cheat_always_hit.has_value() || snap.cheat_fast_mode.has_value() ||
      snap.cheat_slow_mode.has_value() || snap.cheat_stat_boosts.has_value()) {
    out << ",\"cheats\":{";
    bool first = true;
    auto bit = [&](const char* key, const std::optional<bool>& v) {
      if (!v) return;
      if (!first) out << ',';
      first = false;
      out << '"' << key << "\":" << (*v ? "true" : "false");
    };
    bit("noEncounters", snap.cheat_no_encounters);
    bit("battleBoost", snap.cheat_battle_boost);
    bit("autoBattle", snap.cheat_auto_battle);
    bit("godMode", snap.cheat_god_mode);
    bit("maxStamina", snap.cheat_max_stamina);
    bit("freeElements", snap.cheat_free_elements);
    bit("noClip", snap.cheat_no_clip);
    bit("alwaysHit", snap.cheat_always_hit);
    bit("fastMode", snap.cheat_fast_mode);
    bit("slowMode", snap.cheat_slow_mode);
    if (snap.cheat_stat_boosts.has_value()) {
      if (!first) out << ',';
      first = false;
      out << "\"statBoosts\":" << std::clamp(*snap.cheat_stat_boosts, 0, 3);
      out << ",\"stat_boosts\":" << std::clamp(*snap.cheat_stat_boosts, 0, 3);
    }
    out << '}';
  }
  if (snap.player_hp_bars.has_value())
    out << ",\"playerHpBars\":" << (*snap.player_hp_bars ? "true" : "false");
  if (!snap.enemy_hp_mode.empty()) out << ",\"enemyHpMode\":\"" << json_escape(snap.enemy_hp_mode) << '"';
  if (snap.audio_master.has_value() || snap.audio_music.has_value() || snap.audio_sfx.has_value() ||
      snap.audio_ambience.has_value() || snap.audio_menu_sfx.has_value() || snap.audio_voice.has_value() ||
      snap.audio_rumble_intensity.has_value()) {
    out << ",\"audio\":{";
    bool first = true;
    auto fnum = [&](const char* key, const std::optional<float>& v) {
      if (!v) return;
      if (!first) out << ',';
      first = false;
      out << '"' << key << "\":" << *v;
    };
    fnum("master", snap.audio_master);
    fnum("music", snap.audio_music);
    fnum("sfx", snap.audio_sfx);
    fnum("ambience", snap.audio_ambience);
    fnum("menuSfx", snap.audio_menu_sfx);
    fnum("menu_sfx", snap.audio_menu_sfx);
    if (snap.audio_voice) {
      if (!first) out << ',';
      first = false;
      out << "\"voice\":" << *snap.audio_voice << ",\"voiceVolume\":" << *snap.audio_voice;
    }
    fnum("rumbleIntensity", snap.audio_rumble_intensity);
    fnum("rumble_intensity", snap.audio_rumble_intensity);
    out << '}';
  }
  if (!snap.art_mode.empty()) out << ",\"artMode\":\"" << json_escape(snap.art_mode) << '"';
  if (!snap.bgm_source.empty()) out << ",\"bgmSource\":\"" << json_escape(snap.bgm_source) << '"';
  if (!snap.battle_ui.empty()) out << ",\"battleUi\":\"" << json_escape(snap.battle_ui) << '"';
  if (snap.dual_screen_companion.has_value())
    out << ",\"dualScreenCompanion\":" << (*snap.dual_screen_companion ? "true" : "false");
  if (snap.dual_screen_astral_fmv.has_value())
    out << ",\"dualScreenAstralFmv\":" << (*snap.dual_screen_astral_fmv ? "true" : "false");
  if (snap.dual_screen_handshake.has_value())
    out << ",\"dualScreenHandshake\":" << (*snap.dual_screen_handshake ? "true" : "false");
  if (snap.companion_connected.has_value())
    out << ",\"companionConnected\":" << (*snap.companion_connected ? "true" : "false");
  if (snap.dual_screen_active.has_value())
    out << ",\"dualScreenActive\":" << (*snap.dual_screen_active ? "true" : "false");
  if (snap.quick_save_enabled.has_value())
    out << ",\"quickSaveEnabled\":" << (*snap.quick_save_enabled ? "true" : "false");
  if (!snap.features.empty()) {
    out << ",\"features\":[";
    for (size_t i = 0; i < snap.features.size(); ++i) {
      if (i) out << ',';
      const auto& feat = snap.features[i];
      out << "{\"section\":\"" << json_escape(feat.section) << "\",\"label\":\"" << json_escape(feat.label) << "\",\"enabled\":"
          << (feat.enabled ? "true" : "false") << ",\"player\":true,\"settings\":[";
      for (size_t k = 0; k < feat.settings.size(); ++k) {
        const auto& item = feat.settings[k];
        if (k) out << ',';
        out << "{\"key\":\"" << json_escape(item.key) << "\",\"label\":\"" << json_escape(item.label) << "\",\"value\":" << item.value
            << ",\"min\":" << item.min << ",\"max\":" << item.max;
        if (!item.choices.empty()) {
          out << ",\"choices\":[";
          for (size_t channel = 0; channel < item.choices.size(); ++channel) out << (channel ? ",\"" : "\"") << json_escape(item.choices[channel]) << '"';
          out << ']';
        }
        out << '}';
      }
      out << "]}";
    }
    out << ']';
  }
  if (snap.start_paused.has_value()) out << ",\"startPaused\":" << (*snap.start_paused ? "true" : "false");
  if (snap.pause_tint_r.has_value() && snap.pause_tint_g.has_value() && snap.pause_tint_b.has_value()) {
    out << ",\"pauseTint\":[" << *snap.pause_tint_r << ',' << *snap.pause_tint_g << ',' << *snap.pause_tint_b << ']';
  }
  if (!snap.title_phase.empty()) out << ",\"titlePhase\":\"" << json_escape(snap.title_phase) << '"';
  if (!snap.movie_name.empty()) out << ",\"movie\":{\"name\":\"" << json_escape(snap.movie_name) << "\",\"seconds\":" << snap.movie_seconds << '}';
  if (snap.astral_lab.has_value()) {
    const auto& lab = *snap.astral_lab;
    out << ",\"astralLab\":{"
        << "\"active\":" << (lab.active ? "true" : "false") << ','
        << "\"playing\":" << (lab.playing ? "true" : "false") << ','
        << "\"paused\":" << (lab.paused ? "true" : "false") << ','
        << "\"pending\":" << (lab.pending ? "true" : "false") << ','
        << "\"lab\":" << (lab.lab ? "true" : "false") << ','
        << "\"live\":" << (lab.live ? "true" : "false") << ','
        << "\"fadeBoth\":" << (lab.fade_both ? "true" : "false") << ','
        << "\"dualScreen\":" << (lab.dual_screen ? "true" : "false") << ','
        << "\"blankTop\":" << (lab.blank_top ? "true" : "false") << ','
        << "\"offsetHundredths\":" << lab.offset_hundredths << ','
        << "\"transitionMs\":" << lab.transition_ms << ','
        << "\"fadeMs\":" << lab.fade_ms << ','
        << "\"handoffSec\":" << lab.handoff_sec << ','
        << "\"handoffMs\":" << static_cast<int>(std::lround(lab.handoff_sec * 1000.0)) << ','
        << "\"seconds\":" << lab.seconds << ','
        << "\"screen\":\"" << json_escape(lab.screen.empty() ? "top" : lab.screen) << "\","
        << "\"movie\":\"" << json_escape(lab.movie) << "\","
        << "\"fmvUrl\":\"" << json_escape(lab.fmv_url) << "\","
        << "\"videoUrl\":\"" << json_escape(lab.video_url) << "\""
        << '}';
  }
  if (!snap.learned_passcodes.empty()) {
    out << ",\"learnedPasscodes\":[";
    for (size_t i = 0; i < snap.learned_passcodes.size(); ++i) {
      if (i) out << ',';
      out << '"' << json_escape(snap.learned_passcodes[i]) << '"';
    }
    out << ']';
  }
  if (!snap.dialogue_log.empty()) {
    out << ",\"dialogueLog\":[";
    for (size_t i = 0; i < snap.dialogue_log.size(); ++i) {
      if (i) out << ',';
      const auto& elem = snap.dialogue_log[i];
      out << '{'
          << "\"kind\":\"" << json_escape(elem.kind.empty() ? "line" : elem.kind) << "\","
          << "\"face\":" << elem.face << ','
          << "\"speaker\":\"" << json_escape(elem.speaker) << "\","
          << "\"text\":\"" << json_escape(elem.text) << "\","
          << "\"area\":\"" << json_escape(elem.area) << "\","
          << "\"playSeconds\":" << elem.play_seconds
          << '}';
    }
    out << ']';
  }

  out << '}';
  return out.str();
}

std::string info_json(const CompanionSnapshot& snap, const std::string& bind) {
  std::ostringstream out;
  out << '{'
      << "\"protocolVersion\":" << kProtocolVersion << ','
      << "\"server\":\"crosswalk\","
      << "\"engineVersion\":" << (snap.engine_version.empty() ? "null" : ('"' + json_escape(snap.engine_version) + '"')) << ','
      << "\"engineCommit\":" << (snap.engine_commit.empty() ? "null" : ('"' + json_escape(snap.engine_commit) + '"')) << ','
      << "\"capabilities\":";
  append_capabilities(out, snap.capabilities);
  bool commands = false;
  for (const std::string& cap : snap.capabilities) {
    if (cap.rfind("commands.", 0) == 0) {
      commands = true;
      break;
    }
  }
  out << ','
      << "\"commands\":" << (commands ? "true" : "false") << ','
      << "\"bind\":\"" << json_escape(bind) << '"'
      << '}';
  return out.str();
}

std::string health_json(const CompanionSnapshot& snap, bool enabled, const std::string& bind) {
  std::ostringstream out;
  out << '{'
      << "\"protocolVersion\":" << kProtocolVersion << ','
      << "\"health\":\"" << health_name(snap.health) << "\","
      << "\"enabled\":" << (enabled ? "true" : "false") << ','
      << "\"sequence\":" << snap.sequence << ','
      << "\"bind\":\"" << json_escape(bind) << '"'
      << '}';
  return out.str();
}

}  // namespace oc::crosswalk
