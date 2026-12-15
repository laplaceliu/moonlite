#pragma once

#include "moonlite/ecs/world.hpp"

#include <cstddef>
#include <memory>
#include <string_view>
#include <vector>

namespace moonlite::editor {

// Reversible command history stack for Inspector / Gizmo undo & redo
class UndoCommand {
public:
    virtual ~UndoCommand() noexcept = default;
    virtual std::string_view label() const noexcept = 0;
    virtual void execute() noexcept = 0;
    virtual void undo() noexcept = 0;
};

class SetTransformCommand final : public UndoCommand {
public:
    SetTransformCommand(EcsWorld& world, EntityId id, Transform old_t, Transform new_t) noexcept
        : world_(world), id_(id), old_t_(old_t), new_t_(new_t) {}

    std::string_view label() const noexcept override { return "SetTransform"; }
    void execute() noexcept override {
        if (auto* t = world_.try_get_mut<Transform>(id_)) *t = new_t_;
    }
    void undo() noexcept override {
        if (auto* t = world_.try_get_mut<Transform>(id_)) *t = old_t_;
    }

private:
    EcsWorld& world_;
    EntityId id_;
    Transform old_t_;
    Transform new_t_;
};

class UndoHistory {
public:
    void push_and_execute(std::unique_ptr<UndoCommand> cmd) noexcept;
    bool can_undo() const noexcept { return cursor_ > 0; }
    bool can_redo() const noexcept { return cursor_ < stack_.size(); }
    bool undo() noexcept;
    bool redo() noexcept;
    void clear() noexcept { stack_.clear(); cursor_ = 0; }

private:
    std::vector<std::unique_ptr<UndoCommand>> stack_;
    size_t cursor_{0};
};

class SetMaterialCommand final : public UndoCommand {
public:
    SetMaterialCommand(EcsWorld& world, EntityId id, RenderMaterial old_m, RenderMaterial new_m,
                       bool had_component) noexcept
        : world_(world), id_(id), old_m_(old_m), new_m_(new_m), had_component_(had_component) {}

    std::string_view label() const noexcept override { return "SetMaterial"; }
    void execute() noexcept override {
        if (!world_.is_alive(id_)) return;
        if (world_.try_get_mut<RenderMaterial>(id_)) {
            *world_.try_get_mut<RenderMaterial>(id_) = new_m_;
        } else {
            (void)world_.add_component<RenderMaterial>(id_, new_m_);
        }
    }
    void undo() noexcept override {
        if (!world_.is_alive(id_)) return;
        if (had_component_) {
            if (auto* m = world_.try_get_mut<RenderMaterial>(id_)) *m = old_m_;
            else (void)world_.add_component<RenderMaterial>(id_, old_m_);
        } else {
            (void)world_.remove_component<RenderMaterial>(id_);
        }
    }

private:
    EcsWorld& world_;
    EntityId id_;
    RenderMaterial old_m_{};
    RenderMaterial new_m_{};
    bool had_component_{false};
};

class SetLightCommand final : public UndoCommand {
public:
    SetLightCommand(EcsWorld& world, EntityId id, LightComponent old_l, LightComponent new_l,
                    bool had_component) noexcept
        : world_(world), id_(id), old_l_(old_l), new_l_(new_l), had_component_(had_component) {}

    std::string_view label() const noexcept override { return "SetLight"; }
    void execute() noexcept override {
        if (!world_.is_alive(id_)) return;
        if (world_.try_get_mut<LightComponent>(id_)) {
            *world_.try_get_mut<LightComponent>(id_) = new_l_;
        } else {
            (void)world_.add_component<LightComponent>(id_, new_l_);
        }
    }
    void undo() noexcept override {
        if (!world_.is_alive(id_)) return;
        if (had_component_) {
            if (auto* l = world_.try_get_mut<LightComponent>(id_)) *l = old_l_;
            else (void)world_.add_component<LightComponent>(id_, old_l_);
        } else {
            (void)world_.remove_component<LightComponent>(id_);
        }
    }

private:
    EcsWorld& world_;
    EntityId id_;
    LightComponent old_l_{};
    LightComponent new_l_{};
    bool had_component_{false};
};

} // namespace moonlite::editor
