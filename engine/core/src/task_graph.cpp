#include "moonlite/core/task_graph.hpp"

namespace moonlite {

TaskId TaskGraph::add_task(std::string name, StepFn step, std::vector<TaskId> dependencies) noexcept {
    const TaskId id = static_cast<TaskId>(nodes_.size());
    nodes_.push_back(Node{std::move(name), std::move(step), std::move(dependencies), TaskState::Pending, {}});
    return id;
}

void TaskGraph::tick() noexcept {
    for (auto& node : nodes_) {
        if (node.state == TaskState::Completed || node.state == TaskState::Failed) {
            continue;
        }
        bool deps_ready = true;
        bool dep_failed = false;
        for (TaskId dep : node.deps) {
            if (dep >= nodes_.size()) continue;
            if (nodes_[dep].state == TaskState::Failed) {
                dep_failed = true;
                break;
            }
            if (nodes_[dep].state != TaskState::Completed) {
                deps_ready = false;
                break;
            }
        }
        if (dep_failed) {
            node.state = TaskState::Failed;
            node.err = {ErrorCode::InternalError, "dependency task failed"};
            continue;
        }
        if (!deps_ready) continue;

        node.state = TaskState::Running;
        auto res = node.step();
        if (!res) {
            node.state = TaskState::Failed;
            node.err = res.error();
        } else {
            node.state = *res;
        }
    }
}

TaskState TaskGraph::state(TaskId id) const noexcept {
    if (id >= nodes_.size()) return TaskState::Failed;
    return nodes_[id].state;
}

const Error* TaskGraph::error(TaskId id) const noexcept {
    if (id >= nodes_.size() || nodes_[id].state != TaskState::Failed) return nullptr;
    return &nodes_[id].err;
}

bool TaskGraph::all_done() const noexcept {
    for (const auto& n : nodes_) {
        if (n.state != TaskState::Completed && n.state != TaskState::Failed) {
            return false;
        }
    }
    return true;
}

bool TaskGraph::any_failed() const noexcept {
    for (const auto& n : nodes_) {
        if (n.state == TaskState::Failed) return true;
    }
    return false;
}

void TaskGraph::clear() noexcept {
    nodes_.clear();
}

} // namespace moonlite
