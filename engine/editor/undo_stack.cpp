#include "engine/editor/undo_stack.h"

#include "engine/core/reflect.h"

#include <utility>

namespace engine::editor {

TransformCommand::TransformCommand(ecs::EntityId entity, const State& before, const State& after,
                                   std::string label)
    : entity_(entity), before_(before), after_(after), label_(std::move(label)) {}

bool TransformCommand::Apply(ecs::World& world, const State& st) {
    auto* tr = world.TryGet<ecs::TransformComponent>(entity_);
    if (!tr) return false;
    tr->position = st.position;
    tr->rotation = st.rotation;
    tr->scale = st.scale;
    tr->MarkDirty();
    (void)world.UpdateTransformHierarchy();
    return true;
}

bool TransformCommand::Execute(ecs::World& world) { return Apply(world, after_); }
bool TransformCommand::Undo(ecs::World& world) { return Apply(world, before_); }

MeshRendererCommand::MeshRendererCommand(ecs::EntityId entity,
                                         const ecs::MeshRendererComponent& before,
                                         const ecs::MeshRendererComponent& after,
                                         std::string label)
    : entity_(entity), before_(before), after_(after), label_(std::move(label)) {}

bool MeshRendererCommand::Execute(ecs::World& world) {
    auto* mr = world.TryGet<ecs::MeshRendererComponent>(entity_);
    if (!mr) return false;
    *mr = after_;
    mr->dirty = true;
    return true;
}

bool MeshRendererCommand::Undo(ecs::World& world) {
    auto* mr = world.TryGet<ecs::MeshRendererComponent>(entity_);
    if (!mr) return false;
    *mr = before_;
    mr->dirty = true;
    return true;
}

LightCommand::LightCommand(ecs::EntityId entity, bool hadBefore, const ecs::LightComponent& before,
                           bool hasAfter, const ecs::LightComponent& after, std::string label)
    : entity_(entity),
      hadBefore_(hadBefore),
      before_(before),
      hasAfter_(hasAfter),
      after_(after),
      label_(std::move(label)) {}

bool LightCommand::Execute(ecs::World& world) {
    if (!world.IsAlive(entity_)) return false;
    if (hasAfter_) {
        world.Emplace<ecs::LightComponent>(entity_, after_);
    } else {
        world.Remove<ecs::LightComponent>(entity_);
    }
    return true;
}

bool LightCommand::Undo(ecs::World& world) {
    if (!world.IsAlive(entity_)) return false;
    if (hadBefore_) {
        world.Emplace<ecs::LightComponent>(entity_, before_);
    } else {
        world.Remove<ecs::LightComponent>(entity_);
    }
    return true;
}

ReparentCommand::ReparentCommand(ecs::EntityId child, ecs::EntityId oldParent,
                                 ecs::EntityId newParent)
    : child_(child), oldParent_(oldParent), newParent_(newParent) {}

bool ReparentCommand::Execute(ecs::World& world) {
    if (!world.IsAlive(child_)) return false;
    const bool ok = world.SetParent(child_, newParent_);
    if (ok) (void)world.UpdateTransformHierarchy();
    return ok;
}

bool ReparentCommand::Undo(ecs::World& world) {
    if (!world.IsAlive(child_)) return false;
    const bool ok = world.SetParent(child_, oldParent_);
    if (ok) (void)world.UpdateTransformHierarchy();
    return ok;
}

WorldSnapshotCommand::WorldSnapshotCommand(std::string beforeJson, std::string afterJson,
                                           std::string label)
    : beforeJson_(std::move(beforeJson)),
      afterJson_(std::move(afterJson)),
      label_(std::move(label)) {}

bool WorldSnapshotCommand::Execute(ecs::World& world) {
    if (!world.DeserializeSceneJson(afterJson_)) return false;
    (void)world.UpdateTransformHierarchy();
    return true;
}

bool WorldSnapshotCommand::Undo(ecs::World& world) {
    if (!world.DeserializeSceneJson(beforeJson_)) return false;
    (void)world.UpdateTransformHierarchy();
    return true;
}

ReflectedComponentCommand::ReflectedComponentCommand(ecs::EntityId entity,
                                                     std::string componentName,
                                                     std::string beforeJson,
                                                     std::string afterJson, std::string label)
    : entity_(entity),
      componentName_(std::move(componentName)),
      beforeJson_(std::move(beforeJson)),
      afterJson_(std::move(afterJson)),
      label_(std::move(label)) {}

bool ReflectedComponentCommand::Apply(ecs::World& world, const std::string& json) {
    if (!world.IsAlive(entity_)) return false;
    const auto* ci = reflect::ReflectionRegistry::Instance().FindComponent(componentName_);
    if (!ci || !ci->tryGetOnEntity) return false;
    void* ptr = ci->tryGetOnEntity(world, entity_);
    if (!ptr) return false;
    const bool ok = reflect::ReflectionRegistry::DeserializeComponentJson(*ci, ptr, json);
    if (ok && componentName_ == "TransformComponent") {
        (void)world.UpdateTransformHierarchy();
    }
    return ok;
}

bool ReflectedComponentCommand::Execute(ecs::World& world) { return Apply(world, afterJson_); }

bool ReflectedComponentCommand::Undo(ecs::World& world) { return Apply(world, beforeJson_); }

bool UndoStack::PushAndExecute(ecs::World& world, std::unique_ptr<IEditorCommand> cmd) {
    if (!cmd) return false;
    if (!cmd->Execute(world)) return false;
    PushExecuted(std::move(cmd));
    return true;
}

void UndoStack::PushExecuted(std::unique_ptr<IEditorCommand> cmd) {
    if (!cmd) return;
    redoStack_.clear();
    if (undoStack_.size() >= maxDepth_) {
        undoStack_.erase(undoStack_.begin());
    }
    undoStack_.push_back(std::move(cmd));
}

bool UndoStack::Undo(ecs::World& world) {
    if (undoStack_.empty()) return false;
    auto cmd = std::move(undoStack_.back());
    undoStack_.pop_back();
    const bool ok = cmd->Undo(world);
    if (ok) {
        redoStack_.push_back(std::move(cmd));
    }
    return ok;
}

bool UndoStack::Redo(ecs::World& world) {
    if (redoStack_.empty()) return false;
    auto cmd = std::move(redoStack_.back());
    redoStack_.pop_back();
    const bool ok = cmd->Execute(world);
    if (ok) {
        undoStack_.push_back(std::move(cmd));
    }
    return ok;
}

void UndoStack::Clear() {
    undoStack_.clear();
    redoStack_.clear();
}

}  // namespace engine::editor
