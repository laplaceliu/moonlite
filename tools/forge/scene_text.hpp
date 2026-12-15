#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/runtime/scene_manager.hpp"

#include <string_view>

namespace moonlite::forge {

// Human-editable scene source compiled by `forge scene-build <in.txt> <out.scene>` into the
// binary MSCN v2 format understood by the runtime. Line based; '#' starts a comment.
//
//   scene Arena
//
//   entity Floor
//       pos 0 -0.25 0
//       rot 0 0 0 1
//       scale 28 0.5 32
//       parent 0                 # index into the entity list, -1 / omitted = root
//       mesh 1 1 1               # mesh_id material_id flags
//       material 0.2 0.25 0.3 0.3 0.0 0.0 0.0 0.7 1.0
//                                # r g b roughness metallic er eg eb [alpha]
//       velocity 0 0 0
//       physics 1 0 14 0.25 16 0 0.2    # shape motion hx hy hz mass restitution [is_sensor]
//       light 0.2 0.9 1.0 4.5 11 1      # r g b intensity radius [enabled]
//       audio 0.8 220 2 40 1            # gain freq_hz min_dist max_dist [loop]
//       animator 7 1.5 idle             # animator_id speed initial_state
//       script game/lamp                # Luau module resolved through VFS require
//       mat steel                       # named .mat from materials/
//   end
Result<SceneAsset> parse_scene_text(std::string_view text) noexcept;

} // namespace moonlite::forge
