// FieldWorld: the screen. Background layers and floor shadows (SpriteBatch pass), the skinned actors with their reflected copies
// (3D pass), the overlay (screen fog, sequence colour, veils, windows, the room fade, the captured-frame transitions) and the party
// status icons, plus the script-driven screen state behind them: layer masks and tints, the 8F ripple, the fog and entity colours.
#include "game/field_world.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "core/log.h"
#include "game/effects/fx_math.h"
#include "game/field_world_internal.h"
#include "game/mirror_copy.h"
#include "game/model_files.h"
#include "game/model_mods.h"
#include "import/tim.h"
#include "render/texture.h"
#include "render/texture_registry.h"

namespace oc::game {

using namespace field_internal;

// ------------------------------------------------------------------------------------------------ script screen ops
void FieldWorld::bg_layer(int layer, bool on) {
  if (layer < 0 || layer >= 32) return;
  u32 mask = view_.layer_mask();
  mask = on ? (mask | (1u << layer)) : (mask & ~(1u << layer));
  view_.set_layer_mask(mask);
}

void FieldWorld::set_picker_backdrop(bool on) {
  const u32 mask = view_.layer_mask();
  if (on) {
    picker_scroll_x_ = view_.scroll_x(), picker_scroll_y_ = view_.scroll_y();
    view_.set_layer_mask((mask | 2u) & ~1u);
    view_.set_scroll(0, 0, true);
  } else {
    view_.set_layer_mask((mask | 1u) & ~2u);
    view_.set_scroll(picker_scroll_x_, picker_scroll_y_, true);
  }
}

void FieldWorld::draw_room(render::SpriteBatch& sprites, float vw, float vh) {
  if (view_.loaded()) view_.draw(sprites, vw, vh, 1.0f);
}

// C2: the colour of the background group (128 = neutral). RDE draws a group with one brightness, the first byte, on all three
// channels; the second and third bytes are not drawn.
void FieldWorld::set_layer_opacity(int layer, int r, int, int) {
  if (layer < 0) return;
  view_.set_group_tint(static_cast<size_t>(layer), r, r, r);
}

// 8F screen ripple: the six parameters (x / y amplitude in pixels, x / y phase step per column / row, x / y phase advance per tick)
// ramp linearly (16.16) to their targets over p[6] ticks; while active, each column of the warp grid is shifted by
// sin(phase_x + col * step_x) * amp_x and each row by sin(phase_y + row * step_y) * amp_y, the frame drawn so far re-drawn warped at
// ordering-table index p[7] (>= 7). The state and timing run here; the host draws the warp from wave_view(alpha).
void FieldWorld::bg_wave_start(std::span<const s32> params) {
  if (params.size() < 8) return;
  wave_.active = true;
  wave_.ot = std::max(7, static_cast<int>(params[7]));
  wave_.frames = std::max(1, static_cast<int>(params[6]));
  for (size_t i = 0; i < 6; ++i) wave_.step[i] = ((static_cast<s64>(params[i]) << 16) - wave_.cur[i]) / wave_.frames;
  wave_.stop_at_end = false;
  log::debug("field: tick {} BG_WAVE amp {} {} step {} {} speed {} {} over {} ticks, ot {}", tick_count_, params[0], params[1], params[2],
             params[3], params[4], params[5], params[6], params[7]);
}

// 90: mode 0 ramps every parameter to 0 over `arg` ticks and switches off when the ramp ends; 1 waits for the ripple to be off; 2 / 3
// switch it off at once; modes >= 4 never advance.
bool FieldWorld::bg_wave(int mode, int arg) {
  switch (mode) {
    case 0:
      wave_.frames = std::max(1, arg);
      for (size_t i = 0; i < 6; ++i) wave_.step[i] = -wave_.cur[i] / wave_.frames;
      wave_.stop_at_end = true;
      return true;
    case 1: return !wave_.active;
    case 2:
    case 3:
      wave_.active = false;
      return true;
    default: return false;
  }
}

// A ramp tick while the count is above 0; with the stop flag the tick AFTER the count reached 0 zeroes the six values and switches
// the ripple off, so the last ramp value is shown one more tick. The phases advance every tick (by 0 on the switch-off tick).
void FieldWorld::step_wave() {
  wave_.prev_cur = wave_.cur;
  wave_.prev_phase_x = wave_.phase_x;
  wave_.prev_phase_y = wave_.phase_y;
  if (!wave_.active) return;
  if (wave_.frames > 0) {
    for (size_t i = 0; i < 6; ++i) wave_.cur[i] += wave_.step[i];
    --wave_.frames;
  } else if (wave_.stop_at_end) {
    wave_.cur.fill(0);
    wave_.active = false;
    wave_.stop_at_end = false;
  }
  wave_.phase_x += static_cast<s32>(wave_.cur[4] >> 16);
  wave_.phase_y += static_cast<s32>(wave_.cur[5] >> 16);
}

// The ramped 16.16 values and the phase accumulators blended from the previous tick's by the draw fraction, kept fractional so the
// grid lines move by sub-pixel amounts; only phase & 0xFFF matters, so the phases are given modulo one turn.
FieldWorld::WaveView FieldWorld::wave_view(float alpha) const {
  alpha = interp_alpha(alpha);
  WaveView view;
  view.on = wave_.active;
  view.ot = std::max(7, wave_.ot);
  auto value = [&](size_t i) {
    const double blend = static_cast<double>(wave_.prev_cur[i]) + static_cast<double>(wave_.cur[i] - wave_.prev_cur[i]) * alpha;
    return static_cast<float>(blend / 65536.0);
  };
  auto phase = [&](s32 prev, s32 cur) {
    const s32 diff = static_cast<s32>(static_cast<u32>(cur) - static_cast<u32>(prev));
    const double blend = static_cast<double>(prev & 0xFFF) + static_cast<double>(diff) * alpha;
    return static_cast<float>(std::fmod(blend, 4096.0));
  };
  view.warp.amp_x = value(0);
  view.warp.amp_y = value(1);
  view.warp.step_x = value(2);
  view.warp.step_y = value(3);
  view.warp.phase_x = phase(wave_.prev_phase_x, wave_.phase_x);
  view.warp.phase_y = phase(wave_.prev_phase_y, wave_.phase_y);
  return view;
}

void FieldWorld::set_draw_slab(float lo, float hi) {
  slab_min_ = lo;
  slab_max_ = hi;
  view_.set_slab(lo, hi);
}

void FieldWorld::set_shadow_colors(std::span<const u8> rgbx16) {
  lighting_.set_table(rgbx16);
  for (auto& entity : ents_) entity.light_init = false;
}

// 68: the screen fog ramps to (r, g, b) over `frames` ticks (0 counts as 1) in semi-transparency mode `abr`.
void FieldWorld::set_screen_rgb(int abr, int r, int g, int b, int frames) {
  const int ticks = std::max(1, frames);
  const std::array<float, 3> target = {static_cast<float>(r), static_cast<float>(g), static_cast<float>(b)};
  for (size_t i = 0; i < 3; ++i) {
    fog_.target[i] = target[i];
    fog_.step[i] = (target[i] - fog_.cur[i]) / static_cast<float>(ticks);
  }
  fog_.left = ticks;
  fog_.abr = abr;
  static int logged = 0;
  if (logged++ < 4) log::debug("field: tick {} screen fog abr {} rgb {} {} {} over {} frames", tick_count_, abr, r, g, b, ticks);
}

void FieldWorld::set_underwater_rgb(int r, int g, int b) {
  underwater_rgb_ = {r, g, b};
  static int logged = 0;
  if (logged++ < 4) log::debug("field: tick {} underwater RGB {} {} {}", tick_count_, r, g, b);
}

void FieldWorld::set_entity_rgb(int ent, int r, int g, int b) {
  if (valid_ent(ent)) ents_[static_cast<size_t>(ent)].rgb = {static_cast<u8>(r), static_cast<u8>(g), static_cast<u8>(b)};
  static int logged = 0;
  if (logged++ < 4) log::debug("field: tick {} entity {} RGB {} {} {}", tick_count_, ent, r, g, b);
}

bool FieldWorld::tint_active() const { return fog_.cur[0] > 0.5f || fog_.cur[1] > 0.5f || fog_.cur[2] > 0.5f; }

// Start of a tick (and the end of a room load): what is drawn now becomes the start of the next blend.
void FieldWorld::snapshot_drawn() {
  drawn_prev_.fog = fog_.cur;
  for (size_t slot = 0; slot < seq_dim_.size(); ++slot) drawn_prev_.dim[slot] = seq_dim_[slot].cur;
  drawn_prev_.post = seq_post_.cur;
  drawn_prev_.post_rgb = seq_post_.rgb;
  drawn_prev_.bk = bk_.cur;
  drawn_prev_.fade = fade_;
  for (Ent& entity : ents_) {
    entity.tint_prev = RoomLighting::tint(entity.light, entity.rgb);
    entity.shadow_grey_prev = entity.shadow_grey;
  }
  view_.snapshot_group_tint();
}

int FieldWorld::drawn_shadow_grey(const Ent& entity, float alpha) const {
  return static_cast<int>(std::lround(static_cast<float>(entity.shadow_grey_prev) + static_cast<float>(entity.shadow_grey - entity.shadow_grey_prev) * alpha));
}

bool FieldWorld::drawn_prev_shown() const {
  const bool fog = drawn_prev_.fog[0] > 0.5f || drawn_prev_.fog[1] > 0.5f || drawn_prev_.fog[2] > 0.5f;
  return fog || drawn_prev_.fade > 0.001f || drawn_prev_.dim[0] != std::array<int, 3>{} || drawn_prev_.dim[1] != std::array<int, 3>{};
}

// ------------------------------------------------------------------------------------------------ shadows and background
// Per actor, once per tick: the shadow strength eases by 2 toward (R + G + B) / 6 of the entity colour (128 each -> 64),
// toward 0 on a triangle with any of the flags 0x6E000 (stairs, water); an actor that is not drawn has none.
void FieldWorld::step_shadows() {
  for (size_t index = 0; index < ents_.size(); ++index) {
    Ent& entity = ents_[index];
    if (entity.actor.loaded()) ActorShadows::ease_slope(view_.walk(), entity.actor.triangle(), entity.shadow_slope_x, entity.shadow_slope_z);
    if (vm_.entity(static_cast<int>(index)).flags38 & 0x10C420) {
      entity.shadow_grey = 0;
      continue;
    }
    const u32 tri_flags = walk_flags(static_cast<int>(index));
    const int target = (tri_flags & 0x6E000) ? 0 : (entity.rgb[0] + entity.rgb[1] + entity.rgb[2]) / 6;
    const int step = 2;
    entity.shadow_grey = entity.shadow_grey < target ? std::min(target, entity.shadow_grey + step) : std::max(target, entity.shadow_grey - step);
  }
}

// Ordering-table index below which a semi-transparent layer is nearer than at least one drawn actor (an actor's faces sit at camera
// z >> 4 + its layer word): such layers are drawn after the actors, so they blend over the actors behind them, while the depth test
// keeps the actors in front of them on top.
float FieldWorld::late_layer_z() const {
  float farthest = -1e9f;
  for (size_t index = 0; index < ents_.size(); ++index) {
    const Ent& entity = ents_[index];
    if (!entity.actor.loaded() || ent_not_drawn(static_cast<int>(index))) continue;
    const ActorPose& pose = entity.actor.current();
    render::FieldCamera::Projected projected;
    if (!view_.camera().project({pose.x, pose.y, pose.z}, projected)) continue;
    farthest = std::max(farthest, std::floor(std::max(projected.z, 0.0f) / 16.0f) + static_cast<float>(vm_.entity(static_cast<int>(index)).word_b8));
  }
  return farthest;
}

void FieldWorld::draw_background_late(render::SpriteBatch& sprites, float vw, float vh, float alpha) {
  alpha = interp_alpha(alpha);
  if (!view_.loaded()) return;
  view_.set_late(late_layer_z(), true);
  view_.draw(sprites, vw, vh, alpha);
  view_.set_late(-1e9f, false);
}

// The background layers, then one subtractive textured quad per drawn actor on its floor plane, in the ordering-table slot of its
// corner, after the layers (nearer opaque layers hide it; it never writes depth, so it cannot cut into models).
void FieldWorld::draw_background(render::SpriteBatch& sprites, float vw, float vh, float alpha) {
  alpha = interp_alpha(alpha);
  if (!view_.loaded()) return;
  view_.set_late(late_layer_z(), false);
  view_.draw(sprites, vw, vh, alpha);
  view_.set_late(-1e9f, false);
  static const bool no_shadows = std::getenv("OC_FIELD_SHADOWS") && std::getenv("OC_FIELD_SHADOWS")[0] == '0';
  if (!shadows_ok_ || no_shadows || hide_actors_) return;
  std::vector<ShadowParams> shadows;
  for (size_t index = 0; index < ents_.size(); ++index) {
    const Ent& entity = ents_[index];
    if (!casts_shadow(index)) continue;
    const script::Entity& vm_ent = vm_.entity(static_cast<int>(index));
    const ActorPose pose = entity.actor.pose(alpha);
    const bool jumping = entity.motion.active && (entity.motion.kind == script::MotionKind::Jump || entity.motion.kind == script::MotionKind::Tween);
    ShadowParams shadow;
    shadow.x = pose.x;
    shadow.y = jumping ? ground_y(entity) : pose.y;
    shadow.z = pose.z;
    ActorShadows::floor_normal(view_.walk(), entity.actor.triangle(), shadow.normal);
    shadow.scale_x = static_cast<float>(static_cast<s16>(vm_ent.scale[0]));
    shadow.scale_z = static_cast<float>(static_cast<s16>(vm_ent.scale[2]));
    shadow.grey = drawn_shadow_grey(entity, alpha);
    shadow.layer = static_cast<float>(vm_ent.word_b8);
    if (render::FieldCamera::Projected projected; view_.draw_camera().project({shadow.x, shadow.y, shadow.z}, projected) &&
                                                  !in_slab(std::floor(std::max(projected.z, 0.0f) / 16.0f) + shadow.layer))
      continue;
    if (entity.shadow_tile >= 0) {
      shadow.tile_half = entity.shadow_half;
      shadow.tile_uv = render::ShadowPipeline::tile_uv(entity.shadow_tile);
      shadow.tile_slope_x = entity.shadow_slope_x;
      shadow.tile_slope_z = entity.shadow_slope_z;
    }
    shadows.push_back(shadow);
  }
  if (!remote_.empty()) remote_shadows(shadows, alpha);
  const render::Letterbox lb = view_.letterbox(vw, vh);
  float scroll_x, scroll_y;
  view_.scroll_at(alpha, scroll_x, scroll_y);
  shadows_.draw(sprites, view_.draw_camera(), lb, scroll_x, scroll_y, shadows, hd_ && view_.art_mode_hd(), shadow_tiles_.ready() ? shadow_tiles_.tiles() : render::TexRef{});
}

bool FieldWorld::casts_shadow(size_t index) const {
  const Ent& entity = ents_[index];
  return entity.actor.loaded() && !ent_not_drawn(static_cast<int>(index)) && (entity.shadow_grey > 0 || entity.shadow_grey_prev > 0) && !(vm_.entity(static_cast<int>(index)).flags38 & 0x10C420);
}

// [Enhancements] Lighting: each actor flattened straight down onto its own floor height, one tile per actor, standing (Actor::upright_matrix: a
// model leaned toward the camera would lay its whole body's shadow behind it, seen as a dark rim around the figure). The tile is sized to the posed
// mesh, so a raised arm or a wide model on one joint (a boat) stays inside it instead of being cut off at the tile's edge; an actor past the
// mask's tiles keeps the blob. The strength is the PS1 shadow's (water and stairs fade it out the same way).
// The remote members drawn take the tiles left after the room's actors, at the strength of their blob.
void FieldWorld::prepare_shadows(const render::Frame& frame, float alpha) {
  for (Ent& entity : ents_) entity.shadow_tile = -1;
  for (RemoteParties::Party& party : remote_.parties())
    for (RemoteParties::Member& member : party.members) member.shadow_tile = -1;
  if (!cast_shadows_ || shadow_tiles_failed_ || !shadows_ok_ || !view_.loaded()) return;
  if (!shadow_tiles_.ready() && !shadow_tiles_.init(*ctx_)) {
    log::warn("field: shadow pipeline failed, blob shadows only");
    shadow_tiles_failed_ = true;
    return;
  }
  alpha = interp_alpha(alpha);
  static constexpr float kPoseMargin = 72.0f, kMinHalf = 96.0f, kMaxHalf = 640.0f;
  static constexpr int kMaxTiles = static_cast<int>(render::ShadowPipeline::kMaxCasters);
  std::vector<render::Mat4> palette, joints;
  std::vector<float> halves;
  int tile = 0;
  // The next tile: sized to the pose, placed at `floor_y`, the silhouette cast at strength `grey`; returns the tile's half span.
  auto cast_tile = [&](Actor& actor, float floor_y, int grey) {
    if (tile == 0) shadow_tiles_.begin_tiles(frame);
    const ActorPose pose = actor.pose(alpha);
    render::Mat4 model = actor.upright_matrix(alpha);
    actor.palette(alpha, palette);
    const MenuBody* menu = dress(actor, palette, model);
    const assets::ModelAsset* asset = menu ? &menu->body->asset : actor.asset();
    const float reach = asset ? ActorShadows::model_reach(*asset, model, palette, pose.x, pose.z, joints) : 0.0f;
    const float half = std::clamp(reach + kPoseMargin, kMinHalf, kMaxHalf);
    halves.push_back(half);
    shadow_tiles_.place_tile(tile++, pose.x, pose.z, floor_y, half);
    std::array<render::ShadowPipeline::Cast, render::ShadowPipeline::kChannels> casts;
    casts[0] = {{0.0f, 1.0f, 0.0f}, std::clamp(static_cast<float>(grey) / 90.0f, 0.0f, 1.0f)};
    if (menu) {
      render::MeshPipeline::DrawParams parts;
      menu_model_parts(menu->body->asset, parts);
      shadow_tiles_.cast(*menu->body->gpu, model, palette, parts.hidden_meshes, parts.env_meshes, casts);
    } else {
      shadow_tiles_.cast(*actor.gpu(), model, palette, actor.hidden_parts(), 0, casts);
    }
    return half;
  };
  for (size_t index = 0; index < ents_.size() && tile < kMaxTiles; ++index) {
    Ent& entity = ents_[index];
    if (!casts_shadow(index) || !entity.actor.gpu()) continue;
    const bool jumping = entity.motion.active && (entity.motion.kind == script::MotionKind::Jump || entity.motion.kind == script::MotionKind::Tween);
    entity.shadow_tile = tile;
    entity.shadow_half = cast_tile(entity.actor, jumping ? ground_y(entity) : entity.actor.pose(alpha).y, drawn_shadow_grey(entity, alpha));
  }
  if (remote_current())
    for (RemoteParties::Party& party : remote_.parties()) {
      if (!party.visible) continue;
      for (RemoteParties::Member& member : party.members) {
        if (tile >= kMaxTiles || !member.placed || !member.actor.loaded() || !member.actor.gpu() || member.shadow_grey <= 0) continue;
        member.shadow_tile = tile;
        member.shadow_half = cast_tile(member.actor, member.actor.pose(alpha).y, remote_shadow_grey(member));
      }
    }
  if (tile > 0) {
    shadow_tiles_.end_mask();
    shadow_tiles_.soften_tiles(frame, halves);
  }
}

// ------------------------------------------------------------------------------------------------ actors
// The battle model whose detailed body a field model is drawn with. A character model in the cache up to the last menu model is known by its
// byte (the menu models share the battle model numbering). Any other model (a body past the menu models, an NPC wearing a room's own copy of
// a character, a model from elsewhere) is that character's when it has the character's field skeleton and mesh exactly (the first byte that
// matches: Glenn's two field models share both); Lynx's own body (0x33) is a copy of Serge's Lynx body (0x31), the cat and boat bodies copy
// nobody. Serge and Lynx never meet here: their field skeletons differ. The field mesh is read only for a skeleton that matches. A model
// that is no character's is a story NPC's when its body fingerprint is one of npc_bodies'.
FieldWorld::WornModel FieldWorld::worn_body(const std::shared_ptr<ModelHandle>& model) {
  for (const auto& [byte, handle] : char_models_)
    if (handle == model && byte <= kLastMenuModel) return {model, byte, -1};
  if (const auto it = worn_models_.find(model.get()); it != worn_models_.end() && it->second.model.lock() == model) return it->second;
  if (field_skeletons_.empty() || field_skeletons_hd_ != hd_) {
    field_skeletons_.assign(kLastMenuModel + 1, std::nullopt);
    field_skeletons_hd_ = hd_;
    for (int byte = 0; byte <= kLastMenuModel; ++byte)
      if (const std::string stem = model_stem(byte); !stem.empty()) field_skeletons_[static_cast<size_t>(byte)] = read_field_skeleton(*files_, stem);
  }
  int found = -1;
  for (size_t byte = 0; byte < field_skeletons_.size() && found < 0; ++byte) {
    if (!field_skeletons_[byte] || !same_skeleton(model->asset.skeleton, *field_skeletons_[byte])) continue;
    std::string err;
    const auto field = read_model_files(*files_, "fieldobj/player/" + model_stem(static_cast<int>(byte)), &err);
    if (field && same_mesh(model->asset, *field)) found = static_cast<int>(byte);
  }
  int field_mesh = -1;
  if (found < 0) {
    const auto bodies = npc_bodies();
    if (const auto entry = std::ranges::find(bodies, body_fingerprint(model->asset), &NpcBody::fingerprint); entry != bodies.end()) {
      found = entry->battle_model;
      field_mesh = static_cast<int>(entry - bodies.begin());
    }
  }
  return worn_models_[model.get()] = {model, found, field_mesh};
}

// HD models in fields: an actor wearing a character's field model (character model bytes up to the last menu model, the
// numbering the Status screen's body uses) or a story NPC's (worn_body) is drawn with the detailed body, the character's menu model or the
// NPC's battle model, when the two skeletons match (MenuRig::usable). The body is read and matched on first use and again after an art or
// texture change; every model with the same skeleton shares the match. With the HD models in fields off, a character's own field model
// that no mod file replaces is dressed the same way in its all-uses model file (game/model_mods.h), when a mod has one.
const FieldWorld::MenuBody* FieldWorld::dress(const Actor& actor, std::vector<render::Mat4>& palette, render::Mat4& model) {
  if (!files_ || !meshes_ || !actor.model_handle()) return nullptr;
  const ModelHandle* field = actor.model_handle().get();
  const bool all_uses = !menu_models_;
  WornModel worn;
  if (!all_uses) {
    worn = worn_body(actor.model_handle());
  } else if (field->asset.mesh_mod.empty()) {
    for (const auto& [byte, handle] : char_models_)
      if (handle == actor.model_handle() && byte <= kLastMenuModel && has_character_model(*files_, menu_model_stem(byte), hd_)) worn.body = byte;
  }
  const int body = worn.body;
  if (body < 0) return nullptr;
  const unsigned generation = render::texture_registry::generation();
  MenuBody& menu = menu_bodies_[{body, worn.field_mesh}];
  if (menu.generation != generation || menu.all_uses != all_uses || !same_skeleton(menu.skeleton, field->asset.skeleton)) {
    menu = MenuBody{};
    menu.skeleton = field->asset.skeleton;
    menu.generation = generation;
    menu.all_uses = all_uses;
    std::string err;
    auto asset = read_body_model(*files_, body, hd_, &err, all_uses ? MenuModelMods::AllUses : MenuModelMods::Status);
    if (asset && all_uses && asset->mesh_mod.empty()) {
      asset.reset();
      err = "its all-uses model file is not used";
    }
    if (asset) {
      menu.rig = match_body_rig(field->asset, *asset, body);
      if (menu.rig.usable) {
        menu.body = Actor::make_model(*meshes_, std::move(*asset));
      } else {
        log::info("field: detailed body {} not used: {} field joints unmatched ({} with children), bone angles {:.0f} / {:.0f} deg", body_model_stem(body),
                  menu.rig.unmatched, menu.rig.unmatched_inner, menu.rig.bone_p90, menu.rig.bone_max);
      }
    } else {
      log::warn("field: detailed body {}: {}", body, err);
    }
  }
  if (!menu.body || !menu.body->gpu) return nullptr;
  menu_rig_palette(menu.rig, palette, menu_palette_, actor.hidden_parts());
  palette.swap(menu_palette_);
  model = model * render::mat4_scale(menu.rig.scale);
  return &menu;
}

// Each actor in the field ordering-table mode of the mesh pipeline: one slot per face plus the actor's layer word, the shading flags of
// the instance, and the water rule: on a water triangle the faces below the class's water level take the underwater colour and are
// pushed back by the water bias (the room default = layer 0's z), so the semi-transparent water layer blends over them. `wet` selects
// the submerged faces (drawn before the background) or the rest. FE 64 actors take the lit path from the three light slots at their
// waist, with the room's back colour as ambient. An FE 03 entity is drawn a second time reflected across its mirror plane, filed far
// behind (layer 0's z) and flat / untinted, so the nearer layers cover or blend over the copy.
void FieldWorld::draw_actors(render::MeshPipeline& meshes, const render::Frame& frame, float alpha, render::MeshPipeline::DrawParams::WetFaces wet) {
  alpha = interp_alpha(alpha);
  if (!view_.loaded() || hide_actors_) return;
  using Wet = render::MeshPipeline::DrawParams::WetFaces;
  const render::Letterbox lb = view_.letterbox(static_cast<float>(frame.extent.width), static_cast<float>(frame.extent.height));
  float scroll_x, scroll_y;
  view_.scroll_at(alpha, scroll_x, scroll_y);
  const render::Rect scissor = view_.clip_rect(lb, scroll_x, static_cast<float>(frame.extent.width), static_cast<float>(frame.extent.height));
  const render::Mat4 view_proj = view_.draw_camera().view_proj(scroll_x, scroll_y, lb), view = view_.draw_camera().view();
  float water_bias = static_cast<float>(water_bias_);
  if (water_bias_ < 0) {
    water_bias = 8;
    if (const assets::RoomScene* scene = view_.scene(); scene && !scene->layers.empty() && !scene->layers[0].tiles.empty())
      water_bias = static_cast<float>(std::max<int>(8, scene->layers[0].tiles[0].z));
  }
  static const bool no_model_fx = std::getenv("OC_NO_MODEL_FX") != nullptr;
  std::vector<render::Mat4> palette;
  bool begun = false;
  for (size_t index = 0; index < ents_.size(); ++index) {
    Ent& entity = ents_[index];
    if (!entity.actor.loaded() || ent_not_drawn(static_cast<int>(index))) continue;
    const script::Entity& vm_ent = vm_.entity(static_cast<int>(index));
    if (vm_ent.flags38 & 0x100000u) continue;
    const u32 tri_flags = walk_flags(static_cast<int>(index));
    const bool wet_actor = RoomLighting::water_slot(tri_flags) >= 0 && !(vm_ent.flags38 & 0x10C020);
    const int copy_axis = mirror_copy::axis_index(entity.mirror_axis);
    const bool has_copy = copy_axis >= 0 && mirror_copy::drawn(vm_ent.flags270);
    if (wet == Wet::WetOnly && !wet_actor && !has_copy) continue;
    if (!begun) {
      meshes.begin(frame, scissor);
      begun = true;
    }
    entity.actor.use_hd = hd_;
    entity.actor.palette(alpha, palette);
    render::Mat4 model = entity.actor.model_matrix(alpha);
    const MenuBody* menu = dress(entity.actor, palette, model);
    const render::MeshModel& gpu = menu ? *menu->body->gpu : *entity.actor.gpu();
    render::MeshPipeline::DrawParams dp;
    dp.view_proj = view_proj;
    dp.view = view;
    dp.model = model;
    dp.palette = palette;
    dp.linear = view_.linear_filter;
    dp.hd = entity.actor.use_hd;
    dp.shading = character_shading_;
    dp.ot_faces = true;
    dp.ot_bias = static_cast<float>(vm_ent.word_b8);
    dp.water_bias = water_bias;
    dp.hidden_meshes = entity.actor.hidden_parts();
    dp.near_meshes = entity.actor.near_parts();
    if (menu) menu_model_parts(menu->body->asset, dp);
    const auto tint = RoomLighting::tint(entity.light, entity.rgb);
    for (size_t channel = 0; channel < 3; ++channel) dp.tint[channel] = entity.tint_prev[channel] + (tint[channel] - entity.tint_prev[channel]) * alpha;
    if (const int slot = RoomLighting::water_slot(tri_flags); slot >= 0 && !(vm_ent.flags38 & 0x10C020)) {
      dp.water_level = static_cast<float>(vm_.water_level(static_cast<size_t>(slot)));
      for (size_t channel = 0; channel < 3; ++channel) dp.water_tint[channel] = static_cast<float>(underwater_rgb_[channel]) / 128.0f;
    }
    dp.wet_faces = wet;
    dp.model_abr = no_model_fx ? -1 : entity.model_abr;
    if (vm_ent.flags274 & 0x400u) {
      float waist[3];
      if (entity.actor.attach_world(9, waist)) {
        const effects::LightMatrices lm = effects::light_matrices(lights_, {waist[0], waist[1], waist[2]}, true);
        dp.light.on = true;
        for (size_t channel = 0; channel < 3; ++channel)
          dp.light.bk[channel] = (static_cast<float>(drawn_prev_.bk[channel]) + static_cast<float>(bk_.cur[channel] - drawn_prev_.bk[channel]) * alpha) / 256.0f;
        for (size_t light = 0; light < 3; ++light)
          for (size_t channel = 0; channel < 3; ++channel) {
            dp.light.dir[light][channel] = lm.dir[light][channel];
            dp.light.rgb[light][channel] = lm.rgb[light][channel];
          }
      }
    }
    dp.flash = !no_model_fx && entity.flash;
    dp.slot_min = slab_min_;
    dp.slot_max = slab_max_;
    if (wet != Wet::WetOnly || wet_actor) meshes.draw(gpu, dp);
    if (has_copy && wet != Wet::DryOnly) {
      render::Mat4 reflection;
      reflection.at(copy_axis, copy_axis) = -1.0f;
      reflection.at(copy_axis, 3) = static_cast<float>(entity.mirror_plane2);
      render::MeshPipeline::DrawParams copy = dp;
      copy.model = reflection * dp.model;
      copy.ot_bias = mirror_copy::slot(static_cast<float>(vm_ent.word_b8), water_bias);
      copy.water_level = 1e9f;
      copy.wet_faces = Wet::Mixed;
      for (float& channel : copy.tint) channel = 1.0f;
      copy.light.on = false;
      copy.mirror = true;
      copy.flash = false;
      meshes.draw(gpu, copy);
    }
  }
  if (wet != Wet::WetOnly && remote_options_.labels) place_local_label(alpha);
  if (wet != Wet::WetOnly) place_heal_labels(alpha);
  if (wet != Wet::WetOnly && !remote_.empty()) draw_remote_actors(meshes, frame, alpha, scissor, view_proj, view, water_bias, begun);
  if (begun) meshes.end();
}

// ------------------------------------------------------------------------------------------------ overlay
// Screen fog (68): a full-screen flat quad over the picture columns in the PS1 semi-transparency mode of the fog (0 = half add, 1 add,
// 2 subtract, 3 quarter add). Sequence screen colour (2B / 2C): a quad over the whole visible frame, opaque or blended by its mode,
// skipped while black. Then (with `windows`) the transition veil, the windows, the room fade and the captured frame.
void FieldWorld::draw_overlay(render::SpriteBatch& sprites, float vw, float vh, float alpha, bool windows) {
  auto blend = [&](float from, float to) { return from + (to - from) * alpha; };
  std::array<float, 3> fog{};
  for (size_t i = 0; i < 3; ++i) fog[i] = blend(drawn_prev_.fog[i], fog_.cur[i]);
  if ((fog[0] > 0.5f || fog[1] > 0.5f || fog[2] > 0.5f) && white_set_) {
    auto to_u8 = [&](float value) { return static_cast<u8>(std::lround(std::clamp(value, 0.0f, 255.0f))); };
    float gain = 1.0f;
    render::BlendMode mode = render::BlendMode::Subtract;
    switch (fog_.abr) {
      case 0: mode = render::BlendMode::Add; gain = 0.5f; break;
      case 1: mode = render::BlendMode::Add; break;
      case 3: mode = render::BlendMode::Add; gain = 0.25f; break;
      default: break;
    }
    const render::Letterbox lb = view_.letterbox(vw, vh);
    float col0, col1;
    view_.picture_columns(lb, static_cast<float>(view_.scroll_x()), col0, col1);
    sprites.set_blend(mode);
    sprites.draw(white_set_, lb.ox + col0 * lb.scale, lb.oy, (col1 - col0) * lb.scale, render::kFieldRows * lb.scale_y, 0, 0, 1, 1,
                 render::pack_rgba(to_u8(fog[0] * gain), to_u8(fog[1] * gain), to_u8(fog[2] * gain), 255));
    sprites.set_blend(render::BlendMode::Alpha);
  }
  for (size_t slot = 0; slot < seq_dim_.size(); ++slot) {
    const SeqDim& dim = seq_dim_[slot];
    std::array<float, 3> colour{};
    for (size_t i = 0; i < 3; ++i) colour[i] = blend(static_cast<float>(drawn_prev_.dim[slot][i]), static_cast<float>(dim.cur[i]));
    if (colour == std::array<float, 3>{} || !white_set_) continue;
    const render::Letterbox lb = view_.letterbox(vw, vh);
    render::BlendMode mode = render::BlendMode::Alpha;
    float gain = 1.0f;
    u8 opacity = 255;
    switch (dim.mode) {
      case 0: break;
      case 1: opacity = 128; break;
      case 2: mode = render::BlendMode::Add; break;
      case 3: mode = render::BlendMode::Subtract; break;
      default: mode = render::BlendMode::Add; gain = 0.25f; break;
    }
    auto to_u8 = [&](float value) { return static_cast<u8>(std::clamp(static_cast<int>(value * gain + 0.5f), 0, 255)); };
    sprites.set_blend(mode);
    sprites.draw(white_set_, lb.left(), lb.oy, lb.width(), render::kFieldRows * lb.scale_y, 0, 0, 1, 1,
                 render::pack_rgba(to_u8(colour[0]), to_u8(colour[1]), to_u8(colour[2]), opacity));
    sprites.set_blend(render::BlendMode::Alpha);
  }
  if (windows) {
    draw_veil_transition(sprites, vw, vh);
    draw_windows(sprites, vw, vh);
    draw_veil_fade(sprites, vw, vh, alpha);
    draw_capture(sprites, vw, vh);
  }
}

// Rects (filled, or a one-pixel outline; translucent ones at 5 / 8 alpha), lines and ovals (filled, or a band) in their palette colours, and
// images (hd/modui/<n>.png stretched over their rect and turned by their angle about its centre, times their palette colour, translucent ones
// at 5 / 8 alpha; an element's own alpha wins) in element order; items are not drawn; the cursor on its item: an outline 2 pixels out
// pulsing 1 pixel every 8 ticks (style 0), a translucent white fill (1) or nothing (2).
// Coordinates are the message windows' screen (320 x 216 over the dialogue canvas, as ui::DialogueBox places a window), so a text element
// and a rect at the same (x, y) line up; `fit` = the PS1-resolution pass's canvas, as the windows get it.
void FieldWorld::draw_mod_ui(render::SpriteBatch& sprites, float vw, float vh, const render::CanvasFit* fit) {
  using script::ModUi;
  const ModUi& ui = vm_.mod_ui();
  if (!ui.shown || !white_set_) return;
  const render::OverlayFit of = fit ? render::OverlayFit{fit->s, fit->s, fit->ox, fit->oy} : render::overlay_fit(vw, vh);
  const float scale_x = of.sx * ui::kCanvasWidth / ModUi::kScreenW, scale_y = of.sy * ui::kCanvasHeight / ModUi::kScreenH;
  const float left = (vw - ui::kCanvasWidth * of.sx) * 0.5f;
  const auto sx = [&](float x) { return left + x * scale_x; };
  const auto sy = [&](float y) { return of.oy + y * scale_y; };
  const auto colour = [&](u8 index, u8 alpha) {
    const std::array<u8, 3>& rgb = ui.palette[index % ModUi::kPalette];
    return render::pack_rgba(rgb[0], rgb[1], rgb[2], alpha);
  };
  const auto fill = [&](float x0, float y0, float x1, float y1, u32 rgba) {
    sprites.draw(white_set_, sx(x0), sy(y0), (x1 - x0) * scale_x, (y1 - y0) * scale_y, 0, 0, 1, 1, rgba);
  };
  // One field pixel wide.
  const auto line = [&](float x0, float y0, float x1, float y1, u32 rgba) {
    const float dx = x1 - x0, dy = y1 - y0, length = std::hypot(dx, dy);
    if (length <= 0.0f) return;
    const float nx = -dy / length * 0.5f, ny = dx / length * 0.5f;
    const float xy[8] = {sx(x0 + nx), sy(y0 + ny), sx(x1 + nx), sy(y1 + ny), sx(x0 - nx), sy(y0 - ny), sx(x1 - nx), sy(y1 - ny)};
    const float uv[8] = {0, 0, 1, 0, 0, 1, 1, 1};
    sprites.draw_quad(white_set_, xy, uv, rgba);
  };
  const auto outline = [&](float x0, float y0, float x1, float y1, u32 rgba) {
    fill(x0, y0, x1, y0 + 1, rgba);
    fill(x0, y1 - 1, x1, y1, rgba);
    fill(x0, y0, x0 + 1, y1, rgba);
    fill(x1 - 1, y0, x1, y1, rgba);
  };
  // Filled: a fan of wedges from the centre; outlined: a band between the edge and the edge pulled in by `width` pixels.
  const auto oval = [&](const ModUi::Element& element, u32 rgba) {
    constexpr int kSegments = 64;
    const float cx = element.x, cy = element.y, rx = std::abs(element.w), ry = std::abs(element.h);
    if (rx <= 0.0f || ry <= 0.0f) return;
    const bool band = (element.flags & ModUi::kOutline) != 0;
    const float in_rx = band ? std::max(0.0f, rx - element.width) : 0.0f, in_ry = band ? std::max(0.0f, ry - element.width) : 0.0f;
    const float uv[8] = {0, 0, 1, 0, 0, 1, 1, 1};
    for (int i = 0; i < kSegments; ++i) {
      const float a0 = 6.2831853f * static_cast<float>(i) / kSegments, a1 = 6.2831853f * static_cast<float>(i + 1) / kSegments;
      const float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
      const float xy[8] = {sx(cx + rx * c0), sy(cy + ry * s0), sx(cx + rx * c1), sy(cy + ry * s1),
                           sx(cx + in_rx * c0), sy(cy + in_ry * s0), sx(cx + in_rx * c1), sy(cy + in_ry * s1)};
      sprites.draw_quad(white_set_, xy, uv, rgba);
    }
  };
  const float phase = std::cos(static_cast<float>(tick_count_ % 60) * (6.2831853f / 60.0f));
  const float pulse = 0.775f + 0.225f * phase;
  const s16 beat = static_cast<s16>(std::lround(phase));
  const auto alpha = [&](const ModUi::Element& element) -> u8 {
    const u8 a = element.alpha ? element.alpha : element.flags & ModUi::kTranslucent ? u8{0xA0} : u8{0xFF};
    return element.flags & ModUi::kPulse ? static_cast<u8>(static_cast<float>(a) * pulse) : a;
  };
  for (const ModUi::Element& stored : ui.elements) {
    if (!stored.visible) continue;
    ModUi::Element element = stored;
    if (element.flags & ModUi::kBeat) {
      if (element.kind == ModUi::kOval) {
        element.w = static_cast<s16>(element.w + beat);
        element.h = static_cast<s16>(element.h + beat);
      } else if (element.kind == ModUi::kRect || element.kind == ModUi::kImage) {
        element.x = static_cast<s16>(element.x - beat);
        element.y = static_cast<s16>(element.y - beat);
        element.w = static_cast<s16>(element.w + 2 * beat);
        element.h = static_cast<s16>(element.h + 2 * beat);
      }
    }
    if (element.kind == ModUi::kRect) {
      const u32 rgba = colour(element.colour, alpha(element));
      const float x1 = static_cast<float>(element.x + element.w), y1 = static_cast<float>(element.y + element.h);
      if (element.flags & ModUi::kSkin) {
        constexpr float kUnitX = ui::kCanvasWidth / ModUi::kScreenW, kUnitY = ui::kCanvasHeight / ModUi::kScreenH;
        if (ui::DialogueDemo* skin = mod_ui_skin_box())
          skin->draw_frame(element.x * kUnitX, element.y * kUnitY, x1 * kUnitX, y1 * kUnitY, static_cast<float>(alpha(element)) / 255.0f, vw, vh, fit);
      } else if (element.flags & ModUi::kOutline) {
        outline(element.x, element.y, x1, y1, rgba);
      } else {
        fill(element.x, element.y, x1, y1, rgba);
      }
    } else if (element.kind == ModUi::kLine) {
      line(element.x, element.y, element.w, element.h, colour(element.colour, element.alpha ? element.alpha : u8{0xFF}));
    } else if (element.kind == ModUi::kOval) {
      oval(element, colour(element.colour, alpha(element)));
    } else if (element.kind == ModUi::kImage) {
      const ModUiImage& image = mod_ui_image(element.msg);
      if (image.set && element.angle == 0) {
        sprites.draw(image.set, sx(element.x), sy(element.y), element.w * scale_x, element.h * scale_y, 0, 0, 1, 1,
                     colour(element.colour, alpha(element)));
      } else if (image.set) {
        // Corners turned about the centre in field pixels (y down: a positive angle turns clockwise), then to the screen.
        const float turn = static_cast<float>(element.angle) * (6.2831853f / 4096.0f), cos_a = std::cos(turn), sin_a = std::sin(turn);
        const float cx = element.x + element.w * 0.5f, cy = element.y + element.h * 0.5f, hw = element.w * 0.5f, hh = element.h * 0.5f;
        float xy[8];
        const float corner[8] = {-hw, -hh, hw, -hh, -hw, hh, hw, hh};
        for (int k = 0; k < 4; ++k) {
          xy[2 * k] = sx(cx + corner[2 * k] * cos_a - corner[2 * k + 1] * sin_a);
          xy[2 * k + 1] = sy(cy + corner[2 * k] * sin_a + corner[2 * k + 1] * cos_a);
        }
        const float uv[8] = {0, 0, 1, 0, 0, 1, 1, 1};
        sprites.draw_quad(image.set, xy, uv, colour(element.colour, alpha(element)));
      }
    }
  }
  if (ui.selectable(ui.cursor) && ui.cursor_style != ModUi::kCursorNone) {
    const ModUi::Element& item = ui.elements[static_cast<size_t>(ui.cursor)];
    if (ui.cursor_style == ModUi::kCursorHighlight) {
      fill(item.x, item.y, static_cast<float>(item.x + item.w), static_cast<float>(item.y + item.h), render::pack_rgba(255, 255, 255, 0x50));
    } else {
      const float pad = (tick_count_ >> 3) & 1 ? 3.0f : 2.0f;
      outline(item.x - pad, item.y - pad, item.x + item.w + pad, item.y + item.h + pad, render::pack_rgba(255, 255, 0, 255));
    }
  }
}

const FieldWorld::ModUiImage& FieldWorld::mod_ui_image(int number) {
  auto [it, added] = mod_ui_images_.try_emplace(number);
  ModUiImage& image = it->second;
  if (!added || !files_ || !ctx_ || number < 0) return image;
  const std::string path = "hd/modui/" + std::to_string(number) + ".png";
  render::DecodedImage decoded;
  const std::optional<Bytes> raw = files_->read(path);
  if (!raw || !render::decode_image(ByteSpan(raw->data(), raw->size()), decoded) || decoded.width == 0) {
    log::warn("field: mod UI image {} not found or unreadable", path);
    return image;
  }
  if (!mod_ui_sampler_.handle()) mod_ui_sampler_.create(*ctx_, true);
  if (image.tex.create(*ctx_, decoded.width, decoded.height, render::TextureFormat::Rgba8, decoded.rgba.data()))
    image.set = render::TexRef(image.tex, mod_ui_sampler_);
  return image;
}

// The message window whose skin the skinned rects draw: it never shows a message. Follows the player's window skin.
ui::DialogueDemo* FieldWorld::mod_ui_skin_box() {
  if (!mod_ui_skin_ && ctx_ && files_ && sprites_) {
    auto box = std::make_unique<ui::DialogueDemo>();
    if (!box->init(*ctx_, *files_, *sprites_, lang_)) return nullptr;
    box->show_status(false);
    box->set_art_mode(hd_ ? ui::ArtMode::Hd : ui::ArtMode::Original);
    mod_ui_skin_ = std::move(box);
  }
  if (mod_ui_skin_) mod_ui_skin_->set_skin_byte(gs_->option(ui::opt::kCustomWindow) ? gs_->skin : 0);
  return mod_ui_skin_.get();
}

// One message window per text element; a hidden or cleared element (and a room change, which clears the UI) closes its window.
void FieldWorld::sync_mod_ui_windows() {
  using script::ModUi;
  const ModUi& ui = vm_.mod_ui();
  const auto wanted = [&](int id) {
    const ModUi::Element& element = ui.elements[static_cast<size_t>(id)];
    return ui.shown && element.kind == ModUi::kText && element.visible && element.msg >= 0;
  };
  for (ModUiWindow& window : mod_ui_win_) {
    if (window.element < 0 || wanted(window.element)) continue;
    if (window.box) window.box->close();
    window.element = -1;
  }
  if (!ui.shown || !ctx_ || !files_ || !sprites_) return;
  for (int id = 0; id < ModUi::kElements; ++id) {
    if (!wanted(id)) continue;
    const ModUi::Element& element = ui.elements[static_cast<size_t>(id)];
    ModUiWindow* window = nullptr;
    for (ModUiWindow& candidate : mod_ui_win_)
      if (candidate.element == id) window = &candidate;
    if (!window) {
      for (ModUiWindow& candidate : mod_ui_win_)
        if (!window && candidate.element < 0) window = &candidate;
      if (!window) {
        if (!mod_ui_full_logged_) log::warn("field: mod UI: more than {} text elements (the rest are not shown)", mod_ui_win_.size());
        mod_ui_full_logged_ = true;
        continue;
      }
      window->revision = 0;
    }
    if (window->element == id && window->revision == element.revision) continue;
    if (!window->box) {
      auto box = std::make_unique<ui::DialogueDemo>();
      if (!box->init(*ctx_, *files_, *sprites_, lang_)) return;
      box->show_status(false);
      box->set_portrait_set(portrait_set_);
      box->set_mode(hd_ ? ui::ArtMode::Hd : ui::ArtMode::Original);
      window->box = std::move(box);
      install_name_hooks();
    }
    window->element = id;
    window->revision = element.revision;
    ui::DialogueDemo& box = *window->box;
    box.set_label(!(element.flags & ModUi::kFramed));
    box.set_skin_byte(gs_->option(ui::opt::kCustomWindow) ? gs_->skin : 0);
    box.set_portrait(-1);
    box.show(room_id_, element.msg);
    box.set_ps1_window(element.x, element.y);
    // A label, not a dialogue: whole and opaque on the tick it changes (no fade-in, no typing), so a refresh never blinks.
    box.show_at_once();
  }
}

// RDE's button panel: a framed window of four lines of two cells at a fixed place, the cursor's cell orange (the picked cell cyan while it
// is held) and the choice hand before the cursor's cell. Shown whole at once, laid out again when the cursor or the lit cell changes.
void FieldWorld::sync_panel_window() {
  constexpr int kPanelX = 62, kPanelY = 40;
  if (!panel_.is_open()) {
    if (panel_win_ && panel_shown_ >= 0) panel_win_->close();
    panel_shown_ = -1;
    return;
  }
  if (!ctx_ || !files_ || !sprites_) return;
  const auto [lit, colour] = panel_.lit_glyph();
  const int state = (lang_ == import::Lang::Jp ? 1 << 24 : 0) | panel_.cursor_glyph() << 12 | lit << 4 | colour;
  if (state == panel_shown_) return;
  if (!panel_win_) {
    auto box = std::make_unique<ui::DialogueDemo>();
    if (!box->init(*ctx_, *files_, *sprites_, lang_)) return;
    box->show_status(false);
    box->set_mode(hd_ ? ui::ArtMode::Hd : ui::ArtMode::Original);
    panel_win_ = std::move(box);
  }
  import::Message message;
  int glyph = 0;
  for (const char32_t ch : panel_.text()) {
    if (ch == U'\n') {
      message.tokens.push_back({import::TokKind::Newline});
      continue;
    }
    if (glyph == lit) message.tokens.push_back({import::TokKind::Color, colour});
    if (message.tokens.empty() || message.tokens.back().kind != import::TokKind::Text) message.tokens.push_back({import::TokKind::Text});
    message.tokens.back().text += ch;
    if (glyph == lit) message.tokens.push_back({import::TokKind::Color, 0});
    ++glyph;
  }
  message.tokens.push_back({import::TokKind::End});
  panel_win_->set_portrait(-1);
  panel_win_->show_text(message);
  panel_win_->set_ps1_window(kPanelX, kPanelY);
  panel_win_->show_at_once();
  panel_win_->set_glyph_cursor(panel_.cursor_glyph());
  panel_shown_ = state;
}

// The veils and the captured frame after the PS1-resolution window pass, so that the windows sit under the fade as in the other order.
void FieldWorld::draw_overlay_tail(render::SpriteBatch& sprites, float vw, float vh, float alpha) {
  draw_veil_transition(sprites, vw, vh);
  draw_veil_fade(sprites, vw, vh, alpha);
  draw_capture(sprites, vw, vh);
}

// The encounter hand-over's white clear. A 4:3-composed room over a widescreen 3D backdrop (the title) gets the whole widened frame.
void FieldWorld::draw_veil_transition(render::SpriteBatch& sprites, float vw, float vh) {
  if (!transition_white() || !white_set_) return;
  const render::Letterbox lb = view_.letterbox(vw, vh);
  const bool whole = render::screen_extra() > render::wide_extra();
  const render::Letterbox::Rect rect = render::Letterbox::veil_rect(vw, vh);
  const float x = whole ? rect.x : lb.left(), y = whole ? rect.y : lb.oy;
  const float width = whole ? rect.w : lb.width(), height = whole ? rect.h : render::kFieldRows * lb.scale_y;
  sprites.draw(white_set_, x, y, width, height, 0, 0, 1, 1, render::pack_rgba(255, 255, 255, 255));
}

// The slot-0 screen fade over the screen in use (the 4:3 fit, or the whole widened frame in widescreen): it adds toward white for a
// kind 2 room change and subtracts toward black otherwise (room changes, A8, menu returns).
void FieldWorld::draw_veil_fade(render::SpriteBatch& sprites, float vw, float vh, float alpha) {
  const float fade = drawn_prev_.fade + (fade_ - drawn_prev_.fade) * alpha;
  if (fade <= 0.001f || !white_set_) return;
  const u8 level = static_cast<u8>(std::lround(std::clamp(fade, 0.0f, 1.0f) * 255.0f));
  const render::Letterbox::Rect rect = render::Letterbox::veil_rect(vw, vh);
  sprites.set_blend(fade_add_ ? render::BlendMode::Add : render::BlendMode::Subtract);
  sprites.draw(white_set_, rect.x, rect.y, rect.w, rect.h, 0, 0, 1, 1, render::pack_rgba(level, level, level, 255));
  sprites.set_blend(render::BlendMode::Alpha);
}

void FieldWorld::draw_windows(render::SpriteBatch& sprites, float vw, float vh, bool ps1) {
  // A preview's depth: the windows are nearest (an editor's overlays go behind them).
  const bool stamped = sprites.depth_stamp();
  sprites.set_depth_stamp(true);
  draw_group_sprites(sprites, vw, vh, ps1);
  draw_status_icons(sprites, vw, vh, ps1);
  const render::CanvasFit ps1_fit{0.25f, 0.0f, 0.0f};
  const render::CanvasFit* fit = ps1 ? &ps1_fit : nullptr;
  // The mod UI (its rects, then its text windows) under the scripts' own message windows.
  draw_mod_ui(sprites, vw, vh, fit);
  for (auto& window : mod_ui_win_)
    if (window.box && window.element >= 0) window.box->draw(vw, vh, fit);
  if (panel_win_ && panel_.is_open()) panel_win_->draw(vw, vh, fit);
  dialogue_.draw(vw, vh, fit);
  for (auto& window : extra_win_)
    if (window.box) window.box->draw(vw, vh, fit);
  sprites.set_depth_stamp(stamped);
}

// ------------------------------------------------------------------------------------------------ FE 02 captured-frame transitions
void FieldWorld::set_captured_frame(std::vector<u8>&& rgba, u32 width, u32 height) {
  if (!capture_.want || !ctx_ || !sprites_ || width == 0 || height == 0 || rgba.size() < size_t(width) * height * 4) return;
  bool ok = true;
  if (capture_.set && (capture_.tex.width() != width || capture_.tex.height() != height)) {
    capture_.set = {};
    capture_.tex.destroy();
  }
  if (!capture_.set) {
    ok = capture_.tex.create(*ctx_, width, height, render::TextureFormat::Rgba8, rgba.data());
    if (ok) capture_.set = render::TexRef(capture_.tex, white_sampler_);
    ok = ok && capture_.set;
  } else {
    ok = capture_.tex.update(*ctx_, rgba.data());
  }
  capture_.w = width;
  capture_.h = height;
  capture_.ready = ok;
  capture_.want = false;
}

// Kinds 5 / 6 slide the old picture out by 12 pixels per tick (done past 0x140 / 0xF0); the other kinds dim it by the dissolve step
// per tick until the brightness drops below 0.
void FieldWorld::step_capture() {
  if (!capture_.active) return;
  switch (capture_.kind) {
    case 5:
    case 6:
      capture_.slide += 12;
      if (capture_.slide > (capture_.kind == 5 ? 0x140 : 0xF0)) capture_.active = false;
      break;
    default:
      capture_.acc -= capture_.step;
      if (capture_.acc < 0) capture_.active = false;
      break;
  }
}

// The captured old picture over the new room, 1:1 with the field letterbox of the capture's size. In widescreen it covers every
// visible column and the kind-5 slide crosses that whole width in the same ticks. Kinds 5 / 6 draw it opaque, kinds 1 / 3 / 4 additive
// with the brightness (0x80 = full) modulating the texels.
void FieldWorld::draw_capture(render::SpriteBatch& sprites, float vw, float vh) {
  if (!capture_.active || !capture_.set || capture_.w == 0 || capture_.h == 0) return;
  const render::Letterbox dst = view_.letterbox(vw, vh);
  const float capture_w = static_cast<float>(capture_.w), capture_h = static_cast<float>(capture_.h);
  const render::Letterbox src = render::Letterbox::field(capture_w, capture_h);
  const float cols = std::min(dst.w, src.w);
  const float slide_x = capture_.kind == 5 ? static_cast<float>(capture_.slide) * cols / render::kLayerW : 0.0f;
  const float slide_y = capture_.kind == 6 ? static_cast<float>(capture_.slide) : 0.0f;
  const float w = cols - slide_x, h = render::kFieldRows - slide_y;
  if (w <= 0.0f || h <= 0.0f) return;
  const float u0 = src.left() / capture_w, v0 = src.oy / capture_h;
  const float u1 = (src.left() + w * src.scale) / capture_w, v1 = (src.oy + h * src.scale_y) / capture_h;
  if (capture_.kind == 5 || capture_.kind == 6) {
    sprites.draw(capture_.set, dst.left() + slide_x * dst.scale, dst.oy + slide_y * dst.scale_y, w * dst.scale, h * dst.scale_y, u0, v0, u1, v1);
    return;
  }
  const int brightness = std::clamp(capture_.acc >> 16, 0, 0x80);
  const u8 level = static_cast<u8>(std::min(255, brightness * 255 / 128));
  sprites.set_blend(render::BlendMode::Add);
  sprites.draw(capture_.set, dst.left(), dst.oy, w * dst.scale, h * dst.scale_y, u0, v0, u1, v1, render::pack_rgba(level, level, level, 255));
  sprites.set_blend(render::BlendMode::Alpha);
}

// ------------------------------------------------------------------------------------------------ jolt / post pass
// The sequence post pass (3E / 40, on from 3E with identity parameters): the picture zoomed by 4096 / (4096 + trans z) and shifted
// by the translation (scaled like the picture) plus the screen offset, blended by its mode and colour; only a translation / zoom is
// drawn (every rotation the encounter ramp carries is 0). Otherwise the damage jolt: for 8 frames after a hit the previous picture
// is pasted over the new one at 50 %, shifted by (rsin(n * 64) >> 10, rcos(n * 0x39) >> 10) PS1 pixels and scaled by
// 0x1010 + (rsin(n * 128) << 4 >> 12) / 0x1000 about the centre, n = 7 .. 0.
FieldWorld::JoltView FieldWorld::jolt_view(float alpha) const {
  JoltView jolt;
  if (seq_post_.on && jolt_n_ < 0) {
    const SeqPost& post = seq_post_;
    std::array<float, 8> cur{};
    for (size_t i = 0; i < cur.size(); ++i)
      cur[i] = static_cast<float>(drawn_prev_.post[i]) + static_cast<float>(post.cur[i] - drawn_prev_.post[i]) * alpha;
    const float z = 4096.0f + cur[5];
    if (z > 64.0f) {
      jolt.on = jolt.post = true;
      jolt.n = static_cast<int>(tick_count_ & 0x3FFFFFFF);
      jolt.scale = 4096.0f / z;
      jolt.tx = cur[3] * 0.25f * jolt.scale + cur[6];
      jolt.ty = cur[4] * 0.25f * jolt.scale + cur[7];
      jolt.mode = post.abr;
      for (size_t i = 0; i < 3; ++i)
        jolt.rgb[i] = static_cast<int>(std::lround(static_cast<float>(drawn_prev_.post_rgb[i]) + static_cast<float>(post.rgb[i] - drawn_prev_.post_rgb[i]) * alpha));
      return jolt;
    }
  }
  // FE 14: while GF.10 is set and no menu wait runs, the previous output goes over the picture again at 50 %.
  if (jolt_n_ < 0) {
    if (!(vm_.global_flags() & (1u << 10)) || input_.menu_wait != 0) return jolt;
    jolt.on = jolt.post = jolt.echo = true;
    jolt.n = static_cast<int>(tick_count_ & 0x3FFFFFFF);
    jolt.echo_scale = {vm_.global(script::Global::OverlayGridA0), vm_.global(script::Global::OverlayGridA1), vm_.global(script::Global::OverlayGridA2)};
    jolt.echo_rot = {static_cast<s16>(vm_.global(script::Global::OverlayGridB0)), static_cast<s16>(vm_.global(script::Global::OverlayGridB1)),
                     static_cast<s16>(vm_.global(script::Global::OverlayGridB2))};
    return jolt;
  }
  jolt.on = true;
  jolt.n = jolt_n_;
  jolt.tx = static_cast<float>(ps1_sin(jolt_n_ * 64) >> 10);
  jolt.ty = static_cast<float>(ps1_cos(jolt_n_ * 0x39) >> 10);
  jolt.scale = static_cast<float>(((ps1_sin(jolt_n_ * 128) << 4) >> 12) + 0x1010) / 4096.0f;
  return jolt;
}

void FieldWorld::frame_echo_point(const JoltView& view, float share, float& x, float& y) {
  constexpr float kDistance = 512.0f;
  float scale[3];
  for (size_t i = 0; i < 3; ++i) scale[i] = std::pow(static_cast<float>(view.echo_scale[i]) / 4096.0f, share);
  auto angle = [&](size_t i) { return static_cast<int>(std::lround(static_cast<float>(view.echo_rot[i]) * share)); };
  const effects::Mat3 turn = effects::Mat3::from_angles(angle(0), angle(1), angle(2)).scaled_columns(scale[0], scale[1], scale[2]);
  const effects::Vec3 point = turn.apply({x, y, 0.0f});
  const float depth = std::max(1.0f, point[2] + kDistance);
  x = point[0] * kDistance / depth;
  y = point[1] * kDistance / depth;
}

// ------------------------------------------------------------------------------------------------ status icons
// PS1: the four 16-row icons of the systim.bin TIM (flu, burn, sprain, poison, at the u offsets below). HD: the
// hd/map/etc/system-cold|burn|sprain|poison[_<lang>].png images, drawn at a quarter of their size.
void FieldWorld::load_status_icons(bool hd) {
  bool& tried = hd ? icons_tried_hd_ : icons_tried_ps1_;
  if (tried || !files_ || !ctx_ || !sprites_) return;
  tried = true;
  auto& icons = hd ? icons_hd_ : icons_ps1_;
  static constexpr int kU[4] = {0x58, 0x35, 0x12, 0x00}, kW[4] = {0x19, 0x23, 0x23, 0x12};
  if (!hd) {
    auto raw = files_->read("cdrom/map/etc/systim.bin");
    if (!raw || raw->size() < 0x24) return;
    const u8* bytes = raw->data();
    const u32 off = u32(bytes[0x20]) | u32(bytes[0x21]) << 8 | u32(bytes[0x22]) << 16 | u32(bytes[0x23]) << 24;
    if (off >= raw->size()) return;
    auto tim = import::parse_tim(ByteSpan(bytes + off, raw->size() - off));
    if (!tim) return;
    auto image = import::decode_tim(*tim);
    if (!image) return;
    const import::Image rgba = import::to_rgba(*image);
    for (int k = 0; k < 4; ++k) {
      const int w = kW[k], h = 16;
      if (static_cast<u32>(kU[k] + w) > rgba.width || static_cast<u32>(h) > rgba.height) continue;
      std::vector<u8> px(static_cast<size_t>(w) * h * 4);
      for (int y = 0; y < h; ++y)
        std::memcpy(&px[static_cast<size_t>(y) * w * 4], &rgba.pixels[(static_cast<size_t>(y) * rgba.width + static_cast<size_t>(kU[k])) * 4],
                    static_cast<size_t>(w) * 4);
      StatusIcon& icon = icons[static_cast<size_t>(k)];
      if (!icon.tex.create(*ctx_, static_cast<u32>(w), static_cast<u32>(h), render::TextureFormat::Rgba8, px.data())) continue;
      icon.set = render::TexRef(icon.tex, white_sampler_);
      icon.w = static_cast<float>(w);
      icon.h = static_cast<float>(h);
    }
    return;
  }
  static const char* const kName[4] = {"cold", "burn", "sprain", "poison"};
  if (!icon_sampler_.handle()) icon_sampler_.create(*ctx_, true);
  for (int k = 0; k < 4; ++k) {
    const std::string base = std::string("hd/map/etc/system-") + kName[k];
    std::optional<Bytes> raw;
    if (lang_ != import::Lang::Jp) raw = files_->read(base + "_" + import::lang_code(lang_) + ".png");
    if (!raw) raw = files_->read(base + ".png");
    render::DecodedImage image;
    if (!raw || !render::decode_image(ByteSpan(raw->data(), raw->size()), image) || image.width == 0) continue;
    StatusIcon& icon = icons[static_cast<size_t>(k)];
    if (!icon.tex.create(*ctx_, image.width, image.height, render::TextureFormat::Rgba8, image.rgba.data())) continue;
    icon.set = render::TexRef(icon.tex, icon_sampler_);
    icon.w = static_cast<float>(image.width) / 4.0f;
    icon.h = static_cast<float>(image.height) / 4.0f;
  }
}

void FieldWorld::free_status_icons() {
  for (auto* icons : {&icons_ps1_, &icons_hd_})
    for (StatusIcon& icon : *icons) {
      icon.set = {};
      icon.tex.destroy();
    }
  icon_sampler_.destroy();
  icons_tried_ps1_ = icons_tried_hd_ = false;
}

// While the input lock is clear and no room change is pending, whenever a party member has a status with an icon.
bool FieldWorld::status_icons_shown() const {
  return view_.loaded() && !(vm_.global_flags() & script::gflag::kInputLock) && !jump_.active && trans_ == Trans::None &&
         (party_status_bits() & (kStFlu | kStBurn | kStSprain | kStPoison));
}

// One icon per status any party member has (flu, burn, sprain, poison), right-aligned from x 0x130 in that order, y 8..24. Without HD
// art the PS1 icons are used.
void FieldWorld::draw_status_icons(render::SpriteBatch& sprites, float vw, float vh, bool ps1) {
  if (!status_icons_shown()) return;
  const int bits = party_status_bits();
  load_status_icons(hd_);
  const auto* icons = &(hd_ ? icons_hd_ : icons_ps1_);
  if (hd_ && !(*icons)[3].set) {
    load_status_icons(false);
    icons = &icons_ps1_;
  }
  static constexpr int kBit[4] = {kStFlu, kStBurn, kStSprain, kStPoison};
  const render::Letterbox lb = ps1 ? render::Letterbox::identity(vw, vh) : view_.letterbox(vw, vh);
  float acc = 0;
  for (size_t k = 0; k < 4; ++k) {
    const StatusIcon& icon = (*icons)[k];
    if (!(bits & kBit[k]) || !icon.set) continue;
    acc += icon.w;
    const float x = 304.0f - acc, y = 8.0f;
    sprites.draw(icon.set, lb.ox + x * lb.scale, lb.oy + y * lb.scale_y, icon.w * lb.scale, icon.h * lb.scale_y);
  }
}

// ------------------------------------------------------------------------------------------------ group sprites
// The images are the 4x art of cells cell_w x cell_h screen pixels wide, side by side; one texture per file, loaded with the room (in
// both art modes, so a live switch to HD finds them). Classic art draws the PS1 tiles instead.
void FieldWorld::load_group_sprites(std::string_view room) {
  free_group_sprites();
  group_sprites_ = import::room_group_sprites(room);
  if (group_sprites_.empty() || !files_ || !ctx_) return;
  group_sprite_sampler_.create(*ctx_, true);
  for (const import::RoomGroupSprite& row : group_sprites_) {
    const std::string path(row.image);
    if (std::any_of(group_sprite_images_.begin(), group_sprite_images_.end(), [&](const auto& image) { return image->path == path; })) continue;
    auto image = std::make_unique<GroupSpriteImage>();
    image->path = path;
    const auto raw = files_->read(path);
    render::DecodedImage decoded;
    if (raw && render::decode_image(ByteSpan(raw->data(), raw->size()), decoded) && decoded.width > 0 &&
        image->tex.create(*ctx_, decoded.width, decoded.height, render::TextureFormat::Rgba8, decoded.rgba.data()))
      image->set = render::TexRef(image->tex, group_sprite_sampler_);
    else
      log::warn("room {}: group sprite image {} not loaded", room, path);
    group_sprite_images_.push_back(std::move(image));
  }
}

void FieldWorld::free_group_sprites() {
  group_sprites_.clear();
  group_sprite_images_.clear();
  group_sprite_sampler_.destroy();
}

u32 FieldWorld::sprite_groups() const {
  if (!view_.art_mode_hd()) return 0;
  u32 mask = 0;
  for (const import::RoomGroupSprite& row : group_sprites_)
    for (u32 i = 0; i < row.groups; ++i)
      if (row.first_group + i < 32) mask |= 1u << (row.first_group + i);
  return mask;
}

void FieldWorld::draw_group_sprites(render::SpriteBatch& sprites, float vw, float vh, bool ps1) {
  if (group_sprites_.empty() || !view_.loaded() || !view_.art_mode_hd()) return;
  const render::Letterbox lb = ps1 ? render::Letterbox::identity(vw, vh) : view_.letterbox(vw, vh);
  const u32 visible = view_.layer_mask();
  for (const import::RoomGroupSprite& row : group_sprites_) {
    const auto image = std::find_if(group_sprite_images_.begin(), group_sprite_images_.end(), [&](const auto& item) { return item->path == row.image; });
    if (image == group_sprite_images_.end() || !(*image)->set) continue;
    const render::TexRef set = (*image)->set;
    const float tw = static_cast<float>(set.width), th = static_cast<float>(set.height);
    for (u32 i = 0; i < row.groups; ++i) {
      const u32 group = row.first_group + i;
      if (group >= 32 || !((visible >> group) & 1)) continue;
      const float cell = static_cast<float>(row.first_cell + i * row.cell_step);
      const float cw = static_cast<float>(row.cell_w), ch = static_cast<float>(row.cell_h);
      const float x = static_cast<float>(row.x + static_cast<int>(i) * row.x_step), y = static_cast<float>(row.y);
      sprites.draw(set, lb.ox + x * lb.scale, lb.oy + y * lb.scale_y, cw * lb.scale, ch * lb.scale_y, cell * cw * 4.0f / tw, 0.0f,
                   (cell + 1.0f) * cw * 4.0f / tw, std::min(1.0f, ch * 4.0f / th));
    }
  }
}

}  // namespace oc::game
