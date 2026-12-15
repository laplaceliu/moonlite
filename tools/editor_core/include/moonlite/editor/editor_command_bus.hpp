#pragma once

#include "moonlite/editor/editor_session.hpp"
#include "moonlite/editor/scene_document.hpp"
#include "moonlite/ecs/world.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::editor {

enum class CommandType : uint16_t {
    EntityCreate = 0,
    EntityDestroy,
    EntityRename,
    EntitySetParent,
    TransformSet,
    ComponentAdd,
    ComponentRemove,
    ComponentSetField,
    SelectionSet,
    SceneLoad,
    PlayEnter,
    PlayExit,
    PlayPause,
    PlayStep,
    ScriptReload,
    Custom,
};

struct EntityRef {
    uint32_t index{0};
    uint32_t generation{0};

    bool is_null() const noexcept { return generation == 0; }
    EntityId to_entity_id() const noexcept { return EntityId{index & EntityId::kIndexMask, generation & EntityId::kMaxGen}; }
};

struct EditorCommand {
    CommandType type{CommandType::Custom};
    std::string label;
    EntityRef entity{};
    EntityRef parent{};
    std::string component;
    std::string field;
    std::string module;
    std::string json_args{"{}"};
    std::string merge_key;
    bool record_undo{true};
};

struct CommandBatchResult {
    bool ok{true};
    uint32_t applied{0};
    std::string error;
};

// Serializable editor command channel with transactions, 300ms merge coalescing and a
// snapshot-backed undo/redo stack. It is the single mutation path shared by Renderer
// commands, Gizmo/Inspector edits and (later) MCP AI agents.
class EditorCommandBus {
public:
    EditorCommandBus(EcsWorld& world, EditorSession& editor) noexcept;

    // Configurable merge window for tests; defaults to 300ms.
    void set_merge_window_ms(uint64_t ms) noexcept { merge_window_ms_ = ms; }

    // Host hook for runtime-owned commands (PlayEnter/PlayExit/PlayPause/PlayStep/ScriptReload).
    // Return value reports whether the command was handled successfully.
    using CommandHook = std::function<bool(CommandType, const EditorCommand&)>;
    void set_command_hook(CommandHook hook) noexcept { command_hook_ = std::move(hook); }

    // Transactions combine multiple commands into a single Undo unit.
    bool begin_transaction(std::string_view label) noexcept;
    bool commit_transaction() noexcept;
    void abort_transaction() noexcept;
    bool in_transaction() const noexcept { return in_transaction_; }

    // Execute one command; when outside a transaction and record_undo is true this pushes
    // an undo unit (or coalesces with the previous unit when merge_key matches within 300ms).
    CommandBatchResult dispatch(const EditorCommand& cmd) noexcept;
    // Parse and execute a JSON array of EditorCommand objects.
    CommandBatchResult dispatch_json(std::string_view json_array) noexcept;

    bool undo() noexcept;
    bool redo() noexcept;
    bool can_undo() const noexcept { return cursor_ > 0; }
    bool can_redo() const noexcept { return cursor_ < history_.size(); }
    void clear_history() noexcept;
    std::vector<std::string> undo_labels() const noexcept;

private:
    struct HistoryEntry {
        std::string label;
        SceneDocument before;
        std::vector<EntityId> before_ids;
        SceneDocument after;
        std::vector<EntityId> after_ids;
        int32_t before_selection{-1};
        int32_t after_selection{-1};
        std::string merge_key;
        uint64_t timestamp_ms{0};
    };

    bool execute_one(const EditorCommand& cmd, std::string& error) noexcept;
    EntityId resolve_entity(const EntityRef& ref) const noexcept;
    void push_history(HistoryEntry entry, bool allow_merge) noexcept;
    uint64_t now_ms() const noexcept;

    EcsWorld& world_;
    EditorSession& editor_;
    std::vector<HistoryEntry> history_;
    size_t cursor_{0};
    uint64_t merge_window_ms_{300};
    CommandHook command_hook_;

    bool in_transaction_{false};
    std::string txn_label_;
    SceneDocument txn_before_;
    std::vector<EntityId> txn_before_ids_;
    int32_t txn_before_selection_{-1};
    uint32_t txn_command_count_{0};
};

} // namespace moonlite::editor
