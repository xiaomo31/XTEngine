#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/entity.h"
#include "engine/ecs/world.h"

namespace engine::editor {

// E3: Reversible editor command base interface
class IEditorCommand {
public:
    virtual ~IEditorCommand() = default;
    virtual bool Execute(ecs::World& world) = 0;
    virtual bool Undo(ecs::World& world) = 0;
    virtual const char* GetLabel() const noexcept = 0;
};

// Reversible local TRS transform modification
class TransformCommand final : public IEditorCommand {
public:
    struct State {
        Vec3 position{0.0f, 0.0f, 0.0f};
        Quat rotation{0.0f, 0.0f, 0.0f, 1.0f};
        Vec3 scale{1.0f, 1.0f, 1.0f};
    };

    TransformCommand(ecs::EntityId entity, const State& before, const State& after,
                     std::string label = "Transform");

    bool Execute(ecs::World& world) override;
    bool Undo(ecs::World& world) override;
    const char* GetLabel() const noexcept override { return label_.c_str(); }

private:
    bool Apply(ecs::World& world, const State& st);

    ecs::EntityId entity_{};
    State before_{};
    State after_{};
    std::string label_;
};

// Reversible MeshRenderer component edit (primitive, streamed glTF path, material slot, color, visibility)
class MeshRendererCommand final : public IEditorCommand {
public:
    MeshRendererCommand(ecs::EntityId entity, const ecs::MeshRendererComponent& before,
                        const ecs::MeshRendererComponent& after,
                        std::string label = "Edit MeshRenderer");

    bool Execute(ecs::World& world) override;
    bool Undo(ecs::World& world) override;
    const char* GetLabel() const noexcept override { return label_.c_str(); }

private:
    ecs::EntityId entity_{};
    ecs::MeshRendererComponent before_{};
    ecs::MeshRendererComponent after_{};
    std::string label_;
};

// Reversible Light component edit / add / remove
class LightCommand final : public IEditorCommand {
public:
    LightCommand(ecs::EntityId entity, bool hadBefore, const ecs::LightComponent& before,
                 bool hasAfter, const ecs::LightComponent& after, std::string label = "Edit Light");

    bool Execute(ecs::World& world) override;
    bool Undo(ecs::World& world) override;
    const char* GetLabel() const noexcept override { return label_.c_str(); }

private:
    ecs::EntityId entity_{};
    bool hadBefore_ = false;
    ecs::LightComponent before_{};
    bool hasAfter_ = false;
    ecs::LightComponent after_{};
    std::string label_;
};

// Reversible parent-child re-parenting command
class ReparentCommand final : public IEditorCommand {
public:
    ReparentCommand(ecs::EntityId child, ecs::EntityId oldParent, ecs::EntityId newParent);

    bool Execute(ecs::World& world) override;
    bool Undo(ecs::World& world) override;
    const char* GetLabel() const noexcept override { return "Reparent Entity"; }

private:
    ecs::EntityId child_{};
    ecs::EntityId oldParent_{};
    ecs::EntityId newParent_{};
};

// Reversible whole-world snapshot command (used for lossless Delete / Create / Duplicate Undo-Redo)
class WorldSnapshotCommand final : public IEditorCommand {
public:
    WorldSnapshotCommand(std::string beforeJson, std::string afterJson, std::string label);

    bool Execute(ecs::World& world) override;
    bool Undo(ecs::World& world) override;
    const char* GetLabel() const noexcept override { return label_.c_str(); }

private:
    std::string beforeJson_;
    std::string afterJson_;
    std::string label_;
};

// E7: Generic reflection-driven reversible component property command (works for ANY reflected ECS component)
class ReflectedComponentCommand final : public IEditorCommand {
public:
    ReflectedComponentCommand(ecs::EntityId entity, std::string componentName,
                              std::string beforeJson, std::string afterJson,
                              std::string label = "Edit Reflected Component");

    bool Execute(ecs::World& world) override;
    bool Undo(ecs::World& world) override;
    const char* GetLabel() const noexcept override { return label_.c_str(); }

private:
    bool Apply(ecs::World& world, const std::string& json);

    ecs::EntityId entity_{};
    std::string componentName_;
    std::string beforeJson_;
    std::string afterJson_;
    std::string label_;
};

// E3: Bounded Undo / Redo command stack
class UndoStack {
public:
    explicit UndoStack(size_t maxDepth = 128u) noexcept : maxDepth_(maxDepth > 0u ? maxDepth : 1u) {}

    // Executes command immediately and pushes onto undo stack (clears redo history)
    bool PushAndExecute(ecs::World& world, std::unique_ptr<IEditorCommand> cmd);
    // Records an already-applied command (e.g. completed interactive Gizmo drag)
    void PushExecuted(std::unique_ptr<IEditorCommand> cmd);

    bool Undo(ecs::World& world);
    bool Redo(ecs::World& world);

    bool CanUndo() const noexcept { return !undoStack_.empty(); }
    bool CanRedo() const noexcept { return !redoStack_.empty(); }
    size_t GetUndoCount() const noexcept { return undoStack_.size(); }
    size_t GetRedoCount() const noexcept { return redoStack_.size(); }
    const char* GetUndoLabel() const noexcept {
        return undoStack_.empty() ? "" : undoStack_.back()->GetLabel();
    }
    const char* GetRedoLabel() const noexcept {
        return redoStack_.empty() ? "" : redoStack_.back()->GetLabel();
    }

    void Clear();

private:
    size_t maxDepth_ = 128u;
    std::vector<std::unique_ptr<IEditorCommand>> undoStack_;
    std::vector<std::unique_ptr<IEditorCommand>> redoStack_;
};

}  // namespace engine::editor
