#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/core/vfs.h"
#include "engine/gameplay/quest_system.h"
#include "engine/renderer/passes/debug_hud_pass.h"
#include "engine/ui/flex_ui.h"
#include "engine/ui/ttf_sdf_font.h"

namespace engine::gameplay {

struct DialogueChoice {
    std::string textZh;
    std::string textEn;
    std::string nextNodeId;          // Empty closes the dialogue cleanly
    std::string conditionQuestId;    // Optional quest filter
    std::string conditionState;      // Optional: "NotStarted", "Active", "Completed"
    std::string conditionFlag;       // Optional story flag (prefix '!' negates)
    std::string actionScriptModule;  // Optional XTScript module invoked on selection
    std::string actionScriptFn;
    std::string actionArg;
};

struct DialogueNode {
    std::string id;
    std::string speakerZh;
    std::string speakerEn;
    std::string textZh;
    std::string textEn;
    std::vector<DialogueChoice> choices;
};

struct DialogueTree {
    std::string id;
    std::string entryNodeId;
    std::vector<DialogueNode> nodes;
};

struct DialogueActionEvent {
    std::string scriptModule;
    std::string scriptFn;
    std::string arg;
};

// E16: Branching Chinese/English NPC Dialogue System backed by .dialogue.json & XTScript actions,
// rendering translucent adaptive dialogue bubbles and choice buttons via E12 SDF Flex UI (single DrawCall).
class DialogueSystem {
public:
    using ActionCallback = std::function<void(const DialogueActionEvent&)>;

    static bool ParseTreeJson(std::string_view json, DialogueTree& outTree,
                              std::string* outErr = nullptr);

    void RegisterTree(DialogueTree tree);
    bool LoadTreeFromVfs(const Vfs& vfs, std::string_view vfsPath, std::string* outErr = nullptr);

    bool StartDialogue(std::string_view treeId, std::string_view startNodeId = {},
                       const QuestSystem* quests = nullptr);
    void StartDynamicDialogue(DialogueNode singleNode);
    void Close() noexcept;

    bool IsOpen() const noexcept { return open_; }
    const std::string& GetActiveTreeId() const noexcept { return activeTreeId_; }
    const DialogueNode* GetCurrentNode() const noexcept;

    // Evaluates quest/flag conditions and returns choices currently visible to the player
    std::vector<DialogueChoice> GetVisibleChoices(const QuestSystem* quests = nullptr) const;

    // Selects a choice by visible index (0..N-1), triggers any XTScript action callback, and transitions
    bool SelectChoice(size_t visibleChoiceIndex, const QuestSystem* quests = nullptr,
                      const ActionCallback& onAction = nullptr);

    // Renders E12 bilingual SDF Flex dialogue bubble + interactive choice buttons in the unified single DrawCall.
    // Returns true if pointer was captured by the dialogue UI.
    bool BuildFlexUi(ui::SdfFontAtlas& font, float viewportW, float viewportH,
                     const ui::UiPointerState& pointer, bool chineseUi,
                     const QuestSystem* quests,
                     std::vector<renderer::passes::HudVertex>& outOverlayVerts,
                     const ActionCallback& onAction = nullptr);

    void ClearAll();

private:
    static bool ChoicePassesCondition(const DialogueChoice& choice, const QuestSystem* quests);
    const DialogueNode* FindNodeInTree(const DialogueTree& tree,
                                       std::string_view nodeId) const noexcept;

    std::unordered_map<std::string, DialogueTree> trees_;
    bool open_ = false;
    bool usingDynamicNode_ = false;
    std::string activeTreeId_;
    std::string activeNodeId_;
    DialogueNode dynamicNode_{};
};

}  // namespace engine::gameplay
