#pragma once

#include "moonlite/core/error.hpp"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace moonlite {

enum class TaskState : uint8_t {
    Pending = 0,
    Running,
    Completed,
    Failed,
};

using TaskId = uint32_t;

// Explicit state-machine TaskGraph for non-Asyncify async browser/native steps
// (requestAdapter, CreateRenderPipelineAsync, fetch, OPFS, etc.)
class TaskGraph {
public:
    using StepFn = std::function<Result<TaskState>()>;

    TaskId add_task(std::string name, StepFn step, std::vector<TaskId> dependencies = {}) noexcept;
    void tick() noexcept; // Advance ready tasks once per main-loop / rAF frame

    TaskState state(TaskId id) const noexcept;
    const Error* error(TaskId id) const noexcept;
    bool all_done() const noexcept;
    bool any_failed() const noexcept;
    void clear() noexcept;

private:
    struct Node {
        std::string name;
        StepFn step;
        std::vector<TaskId> deps;
        TaskState state{TaskState::Pending};
        Error err{};
    };
    std::vector<Node> nodes_;
};

} // namespace moonlite
