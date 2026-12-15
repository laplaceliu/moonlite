#pragma once

#include "moonlite/editor/scene_document.hpp"

namespace moonlite::editor {

// IDE Play-Mode snapshot & rollback controller (engine_design.md Part II §4)
class PlayModeSession {
public:
    bool enter_play(EcsWorld& world) noexcept;
    bool exit_play_rollback(EcsWorld& world) noexcept;
    bool exit_play_rollback_with_ids(EcsWorld& world, std::vector<EntityId>& out_ids) noexcept;
    bool is_playing() const noexcept { return playing_; }

private:
    bool playing_{false};
    SceneDocument pre_play_snapshot_;
};

} // namespace moonlite::editor
