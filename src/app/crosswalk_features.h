#pragma once
// CrossWalk's links to optional features. CrossWalk builds and runs with or without each of them.
//
// A feature in the feature table needs nothing here to reach the companion: every player feature is published, with the settings
// offers() picks. A feature whose code CrossWalk calls defines an OC_FEATURE_<NAME> macro in its own
// header and gets one adapter below: the #ifdef branch uses the feature, the #else branch is what CrossWalk does without it.
#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>

#include "core/features.h"
#include "crosswalk/snapshot.h"
#include "data/char_name.h"
#include "game/field_world.h"
#include "platform/config.h"
#include "ui/world_name.h"

namespace oc::app::crosswalk_features {

// ---- The feature table ---------------------------------------------------------------------------------------------------------

// A feature by its section, nullptr when this build does not have it.
inline const features::Feature* find(std::string_view section) { return features::find(features::table(), section); }

inline bool enabled(const features::Resolved& resolved, std::string_view section) {
  const features::Feature* feature = find(section);
  return feature && resolved.enabled(feature->id);
}

// Settings of Mods tab features the companion lists under their feature. QoL and Graphics features list all of theirs.
struct Offered {
  std::string_view section, key;
};
inline constexpr std::array<Offered, 2> kOffered = {{{"PartySwap", "ResultsAllBoosts"}, {"PartySwap", "StatBoosts"}}};

inline bool offers(const features::Feature& feature, const features::Setting& setting) {
  if (std::string_view(setting.key) == "Enabled") return false;
#ifdef OC_FEATURE_LIVE_REFRESH
  if (feature.menu != features::Menu::Engine) return true;
#endif
  return std::any_of(kOffered.begin(), kOffered.end(), [&](const Offered& each) { return each.section == feature.section && each.key == setting.key; });
}

inline int stat_boosts(const platform::Config& config);

inline ::oc::crosswalk::CompanionSnapshot::FeatureSnap snapshot(const features::Feature& feature, const features::Resolved& resolved,
                                                                const platform::Config& config, bool on) {
  ::oc::crosswalk::CompanionSnapshot::FeatureSnap out;
  out.section = feature.section;
  out.label = feature.label;
  out.enabled = on;
  for (const features::Setting& setting : feature.settings) {
    if (!offers(feature, setting)) continue;
    ::oc::crosswalk::CompanionSnapshot::FeatureSettingSnap row;
    row.key = setting.key;
    row.label = setting.label;
    row.value = resolved.value(feature.id, setting.key);
    if (std::string_view(feature.section) == "PartySwap" && row.key == "StatBoosts") row.value = stat_boosts(config);
    row.min = setting.min;
    row.max = setting.max;
    for (const char* choice : setting.choices) row.choices.emplace_back(choice);
    out.settings.push_back(std::move(row));
  }
  return out;
}

// ---- Party Swap follow-ons: Stat Boosts ----------------------------------------------------------------------------------------

// 0 Active Party Only, 1 Active + Swapped, 2 Active Plus Reserve, 3 Full roster growth and heals. Without it, Growth for everyone is 0 or 3.
inline int stat_boosts(const platform::Config& config) {
#ifdef OC_FEATURE_STAT_BOOSTS
  return config.cheats.stat_boost_mode();
#else
  return config.cheats.shared_growth ? 3 : 0;
#endif
}

inline void set_stat_boosts(platform::Config& config, int mode, bool toggle) {
#ifdef OC_FEATURE_STAT_BOOSTS
  config.cheats.set_stat_boost_mode(toggle ? (config.cheats.stat_boost_mode() + 1) % 4 : mode);
#else
  config.cheats.shared_growth = toggle ? !config.cheats.shared_growth : mode >= 3;
#endif
}

// A setting kept outside [Features]. True when it was handled here.
inline bool set_shared_setting(platform::Config& config, const features::Feature& feature, std::string_view key, int value) {
  if (std::string_view(feature.section) == "PartySwap" && key == "StatBoosts") {
    set_stat_boosts(config, value, false);
    return true;
  }
  return false;
}

// ---- Extra Settings ------------------------------------------------------------------------------------------------------------

inline float* extra_volume(platform::Config& config, std::string_view key) {
#ifdef OC_FEATURE_SOUND_SETTINGS
  if (key == "ambience" || key == "ambience_volume") return &config.ambience;
  if (key == "menu_sfx" || key == "menu_sfx_volume") return &config.menu_sfx;
  if (key == "rumble") return &config.rumble_intensity;
#else
  (void)config, (void)key;
#endif
  return nullptr;
}

inline std::array<float, 3> extra_volumes(const platform::Config& config) {
#ifdef OC_FEATURE_SOUND_SETTINGS
  return {config.ambience, config.menu_sfx, config.rumble_intensity};
#else
  (void)config;
  return {};
#endif
}

inline void publish_extra_volumes(const platform::Config& config, ::oc::crosswalk::CompanionSnapshot& snap) {
#ifdef OC_FEATURE_SOUND_SETTINGS
  snap.audio_ambience = config.ambience;
  snap.audio_menu_sfx = config.menu_sfx;
  snap.audio_rumble_intensity = std::clamp(config.rumble_intensity, 0.0f, 3.0f);
#else
  (void)config, (void)snap;
#endif
}

// ---- Razzly tech labels --------------------------------------------------------------------------------------------------------

inline std::string element_label(int id, const std::string& name) {
#ifdef OC_FEATURE_RAZZLY_TECH_LABELS
  return data::tech_label(id, name);
#else
  (void)id;
  return name;
#endif
}

// ---- Passcode Reminders --------------------------------------------------------------------------------------------------------

inline void publish_passcodes(const game::FieldWorld& world, ::oc::crosswalk::CompanionSnapshot& snap) {
#ifdef OC_FEATURE_PASSCODE_REMINDERS
  snap.learned_passcodes = world.learned_passcodes();
#else
  (void)world, (void)snap;
#endif
}

// ---- World Indicator on Opassa Beach -------------------------------------------------------------------------------------------

// Whether `map` is Opassa Beach, whose world CrossWalk takes from App::opassa_home.
inline bool on_opassa(int map) {
#ifdef OC_FEATURE_OPASSA_WORLD_NAME
  return ui::WorldName::opassa_map(map);
#else
  (void)map;
  return false;
#endif
}

}  // namespace oc::app::crosswalk_features
