#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace engine::gameplay {

enum class QuestState : uint8_t {
    NotStarted = 0,
    Active = 1,
    Completed = 2,
    Failed = 3,
};

inline const char* QuestStateName(QuestState s) noexcept {
    switch (s) {
        case QuestState::NotStarted: return "NotStarted";
        case QuestState::Active: return "Active";
        case QuestState::Completed: return "Completed";
        case QuestState::Failed: return "Failed";
    }
    return "NotStarted";
}

struct QuestObjective {
    std::string id;
    std::string titleZh;
    std::string titleEn;
    int32_t currentCount = 0;
    int32_t targetCount = 1;

    bool IsDone() const noexcept { return currentCount >= targetCount; }
};

struct QuestStage {
    std::string id;
    std::string summaryZh;
    std::string summaryEn;
    std::vector<QuestObjective> objectives;
    std::string onEnterScriptModule;
    std::string onEnterScriptFn;

    bool IsComplete() const noexcept {
        for (const auto& obj : objectives) {
            if (!obj.IsDone()) return false;
        }
        return !objectives.empty();
    }
};

struct QuestDef {
    std::string id;
    std::string titleZh;
    std::string titleEn;
    std::string descriptionZh;
    std::string descriptionEn;
    std::vector<QuestStage> stages;
    std::string rewardTextZh;
    std::string rewardTextEn;
};

struct QuestRuntime {
    QuestDef def{};
    QuestState state = QuestState::NotStarted;
    uint32_t currentStageIndex = 0u;

    const QuestStage* GetCurrentStage() const noexcept {
        if (currentStageIndex < def.stages.size()) {
            return &def.stages[currentStageIndex];
        }
        return nullptr;
    }
    QuestStage* GetCurrentStage() noexcept {
        if (currentStageIndex < def.stages.size()) {
            return &def.stages[currentStageIndex];
        }
        return nullptr;
    }
};

struct QuestEvent {
    enum class Kind : uint8_t {
        Started = 0,
        ObjectiveUpdated = 1,
        StageAdvanced = 2,
        Completed = 3,
        Failed = 4,
    };
    Kind kind = Kind::Started;
    std::string questId;
    uint32_t stageIndex = 0u;
    std::string objectiveId;
    std::string scriptModule;
    std::string scriptFn;
};

// E16: Multi-stage Quest State Machine & persistent story flag blackboard.
// Automatically advances stages on objective completion and supports lossless JSON save/load.
class QuestSystem {
public:
    using EventCallback = std::function<void(const QuestEvent&)>;

    void SetEventCallback(EventCallback cb) { eventCallback_ = std::move(cb); }

    void RegisterQuest(QuestDef def);
    bool HasQuest(std::string_view questId) const;
    const QuestRuntime* GetQuest(std::string_view questId) const;
    const QuestRuntime* GetTrackedQuest() const;
    std::vector<const QuestRuntime*> GetAllQuests() const;

    bool StartQuest(std::string_view questId);
    bool SetObjectiveProgress(std::string_view questId, std::string_view objectiveId,
                              int32_t count);
    bool AddObjectiveProgress(std::string_view questId, std::string_view objectiveId,
                              int32_t delta);
    int32_t GetObjectiveProgress(std::string_view questId, std::string_view objectiveId) const;
    bool AdvanceStage(std::string_view questId);
    bool CompleteQuest(std::string_view questId);
    bool FailQuest(std::string_view questId);

    QuestState GetState(std::string_view questId) const noexcept;
    uint32_t GetStageIndex(std::string_view questId) const noexcept;
    uint32_t GetCompletedCount() const noexcept;
    uint32_t GetActiveCount() const noexcept;

    // Persistent narrative / gameplay flags
    void SetFlag(std::string_view key, std::string_view value);
    std::string GetFlag(std::string_view key) const;
    bool HasFlag(std::string_view key) const;

    // Resets runtime progress back to NotStarted & clears flags (preserves registered definitions)
    void ResetProgress();
    void ClearAll();

    // Lossless JSON persistence for SaveGameManager & hot-reload preservation
    std::string SerializeStateJson() const;
    bool DeserializeStateJson(std::string_view json);

private:
    void EmitEvent(const QuestEvent& ev) const;
    QuestRuntime* FindMutable(std::string_view questId);

    std::vector<std::string> questOrder_;
    std::unordered_map<std::string, QuestRuntime> quests_;
    std::unordered_map<std::string, std::string> flags_;
    std::string trackedQuestId_;
    EventCallback eventCallback_;
};

}  // namespace engine::gameplay
