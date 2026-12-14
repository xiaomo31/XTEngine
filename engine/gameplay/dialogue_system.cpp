#include "engine/gameplay/dialogue_system.h"

#include <algorithm>
#include <cstdio>

namespace engine::gameplay {

namespace {

void SkipWs(std::string_view s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
}

bool ParseJsonString(std::string_view s, size_t& i, std::string& out) {
    SkipWs(s, i);
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    out.clear();
    while (i < s.size()) {
        const char c = s[i++];
        if (c == '\\' && i < s.size()) {
            const char e = s[i++];
            switch (e) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                default: out.push_back(e); break;
            }
        } else if (c == '"') {
            return true;
        } else {
            out.push_back(c);
        }
    }
    return false;
}

void SkipJsonValue(std::string_view s, size_t& i) {
    SkipWs(s, i);
    if (i >= s.size()) return;
    if (s[i] == '"') {
        std::string tmp;
        (void)ParseJsonString(s, i, tmp);
    } else if (s[i] == '{' || s[i] == '[') {
        const char openC = s[i];
        const char closeC = (openC == '{') ? '}' : ']';
        int depth = 0;
        bool inStr = false;
        while (i < s.size()) {
            const char c = s[i++];
            if (c == '"' && (i < 2u || s[i - 2u] != '\\')) inStr = !inStr;
            if (!inStr) {
                if (c == openC) ++depth;
                else if (c == closeC && --depth == 0) break;
            }
        }
    } else {
        while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']') ++i;
    }
}

bool ParseChoiceObject(std::string_view s, size_t& i, DialogueChoice& outChoice) {
    SkipWs(s, i);
    if (i >= s.size() || s[i] != '{') return false;
    ++i;
    while (i < s.size()) {
        SkipWs(s, i);
        if (i < s.size() && s[i] == '}') {
            ++i;
            return true;
        }
        std::string key;
        if (!ParseJsonString(s, i, key)) return false;
        SkipWs(s, i);
        if (i >= s.size() || s[i] != ':') return false;
        ++i;
        std::string val;
        if (key == "textZh") {
            if (!ParseJsonString(s, i, outChoice.textZh)) return false;
        } else if (key == "textEn") {
            if (!ParseJsonString(s, i, outChoice.textEn)) return false;
        } else if (key == "next") {
            if (!ParseJsonString(s, i, outChoice.nextNodeId)) return false;
        } else if (key == "conditionQuestId") {
            if (!ParseJsonString(s, i, outChoice.conditionQuestId)) return false;
        } else if (key == "conditionState") {
            if (!ParseJsonString(s, i, outChoice.conditionState)) return false;
        } else if (key == "conditionFlag") {
            if (!ParseJsonString(s, i, outChoice.conditionFlag)) return false;
        } else if (key == "actionModule") {
            if (!ParseJsonString(s, i, outChoice.actionScriptModule)) return false;
        } else if (key == "actionFn") {
            if (!ParseJsonString(s, i, outChoice.actionScriptFn)) return false;
        } else if (key == "actionArg") {
            if (!ParseJsonString(s, i, outChoice.actionArg)) return false;
        } else {
            SkipJsonValue(s, i);
        }
        SkipWs(s, i);
        if (i < s.size() && s[i] == ',') ++i;
    }
    return false;
}

bool ParseNodeObject(std::string_view s, size_t& i, DialogueNode& outNode) {
    SkipWs(s, i);
    if (i >= s.size() || s[i] != '{') return false;
    ++i;
    while (i < s.size()) {
        SkipWs(s, i);
        if (i < s.size() && s[i] == '}') {
            ++i;
            return true;
        }
        std::string key;
        if (!ParseJsonString(s, i, key)) return false;
        SkipWs(s, i);
        if (i >= s.size() || s[i] != ':') return false;
        ++i;
        SkipWs(s, i);
        if (key == "id") {
            if (!ParseJsonString(s, i, outNode.id)) return false;
        } else if (key == "speakerZh") {
            if (!ParseJsonString(s, i, outNode.speakerZh)) return false;
        } else if (key == "speakerEn") {
            if (!ParseJsonString(s, i, outNode.speakerEn)) return false;
        } else if (key == "textZh") {
            if (!ParseJsonString(s, i, outNode.textZh)) return false;
        } else if (key == "textEn") {
            if (!ParseJsonString(s, i, outNode.textEn)) return false;
        } else if (key == "choices" && i < s.size() && s[i] == '[') {
            ++i;
            while (i < s.size()) {
                SkipWs(s, i);
                if (i < s.size() && s[i] == ']') {
                    ++i;
                    break;
                }
                DialogueChoice ch{};
                if (!ParseChoiceObject(s, i, ch)) return false;
                outNode.choices.push_back(std::move(ch));
                SkipWs(s, i);
                if (i < s.size() && s[i] == ',') ++i;
            }
        } else {
            SkipJsonValue(s, i);
        }
        SkipWs(s, i);
        if (i < s.size() && s[i] == ',') ++i;
    }
    return false;
}

}  // namespace

bool DialogueSystem::ParseTreeJson(std::string_view json, DialogueTree& outTree,
                                   std::string* outErr) {
    outTree = {};
    size_t i = 0u;
    SkipWs(json, i);
    if (i >= json.size() || json[i] != '{') {
        if (outErr) *outErr = "Expected JSON object at root of .dialogue.json";
        return false;
    }
    ++i;
    while (i < json.size()) {
        SkipWs(json, i);
        if (i < json.size() && json[i] == '}') {
            ++i;
            break;
        }
        std::string key;
        if (!ParseJsonString(json, i, key)) {
            if (outErr) *outErr = "Expected string key in .dialogue.json";
            return false;
        }
        SkipWs(json, i);
        if (i >= json.size() || json[i] != ':') {
            if (outErr) *outErr = "Expected ':' after key in .dialogue.json";
            return false;
        }
        ++i;
        SkipWs(json, i);
        if (key == "id") {
            if (!ParseJsonString(json, i, outTree.id)) return false;
        } else if (key == "entry") {
            if (!ParseJsonString(json, i, outTree.entryNodeId)) return false;
        } else if (key == "nodes" && i < json.size() && json[i] == '[') {
            ++i;
            while (i < json.size()) {
                SkipWs(json, i);
                if (i < json.size() && json[i] == ']') {
                    ++i;
                    break;
                }
                DialogueNode node{};
                if (!ParseNodeObject(json, i, node)) {
                    if (outErr) *outErr = "Malformed dialogue node in .dialogue.json";
                    return false;
                }
                outTree.nodes.push_back(std::move(node));
                SkipWs(json, i);
                if (i < json.size() && json[i] == ',') ++i;
            }
        } else {
            SkipJsonValue(json, i);
        }
        SkipWs(json, i);
        if (i < json.size() && json[i] == ',') ++i;
    }

    if (outTree.id.empty() || outTree.nodes.empty()) {
        if (outErr) *outErr = "Dialogue tree missing id or nodes";
        return false;
    }
    if (outTree.entryNodeId.empty()) {
        outTree.entryNodeId = outTree.nodes.front().id;
    }
    return true;
}

void DialogueSystem::RegisterTree(DialogueTree tree) {
    if (tree.id.empty() || tree.nodes.empty()) return;
    if (tree.entryNodeId.empty()) tree.entryNodeId = tree.nodes.front().id;
    const std::string id = tree.id;
    trees_[id] = std::move(tree);
}

bool DialogueSystem::LoadTreeFromVfs(const Vfs& vfs, std::string_view vfsPath,
                                     std::string* outErr) {
    std::string text;
    if (!vfs.ReadText(vfsPath, text)) {
        if (outErr) *outErr = "Failed to read dialogue file from VFS: " + std::string(vfsPath);
        return false;
    }
    DialogueTree tree{};
    if (!ParseTreeJson(text, tree, outErr)) return false;
    RegisterTree(std::move(tree));
    return true;
}

const DialogueNode* DialogueSystem::FindNodeInTree(const DialogueTree& tree,
                                                   std::string_view nodeId) const noexcept {
    for (const auto& n : tree.nodes) {
        if (n.id == nodeId) return &n;
    }
    return nullptr;
}

bool DialogueSystem::StartDialogue(std::string_view treeId, std::string_view startNodeId,
                                   const QuestSystem* /*quests*/) {
    auto it = trees_.find(std::string(treeId));
    if (it == trees_.end()) return false;
    const std::string targetNode =
        startNodeId.empty() ? it->second.entryNodeId : std::string(startNodeId);
    if (!FindNodeInTree(it->second, targetNode)) return false;
    activeTreeId_ = it->first;
    activeNodeId_ = targetNode;
    usingDynamicNode_ = false;
    open_ = true;
    return true;
}

void DialogueSystem::StartDynamicDialogue(DialogueNode singleNode) {
    dynamicNode_ = std::move(singleNode);
    activeTreeId_ = "__dynamic__";
    activeNodeId_ = dynamicNode_.id.empty() ? "dynamic" : dynamicNode_.id;
    usingDynamicNode_ = true;
    open_ = true;
}

void DialogueSystem::Close() noexcept {
    open_ = false;
    usingDynamicNode_ = false;
    activeTreeId_.clear();
    activeNodeId_.clear();
}

const DialogueNode* DialogueSystem::GetCurrentNode() const noexcept {
    if (!open_) return nullptr;
    if (usingDynamicNode_) return &dynamicNode_;
    auto it = trees_.find(activeTreeId_);
    if (it == trees_.end()) return nullptr;
    return FindNodeInTree(it->second, activeNodeId_);
}

bool DialogueSystem::ChoicePassesCondition(const DialogueChoice& choice,
                                           const QuestSystem* quests) {
    if (!choice.conditionQuestId.empty()) {
        if (!quests) return false;
        const std::string cur = QuestStateName(quests->GetState(choice.conditionQuestId));
        if (!choice.conditionState.empty() && cur != choice.conditionState) {
            return false;
        }
    }
    if (!choice.conditionFlag.empty()) {
        if (!quests) return false;
        if (choice.conditionFlag.front() == '!') {
            if (quests->HasFlag(choice.conditionFlag.substr(1u))) return false;
        } else {
            if (!quests->HasFlag(choice.conditionFlag)) return false;
        }
    }
    return true;
}

std::vector<DialogueChoice> DialogueSystem::GetVisibleChoices(const QuestSystem* quests) const {
    std::vector<DialogueChoice> out;
    const DialogueNode* node = GetCurrentNode();
    if (!node) return out;
    for (const auto& ch : node->choices) {
        if (ChoicePassesCondition(ch, quests)) {
            out.push_back(ch);
        }
    }
    return out;
}

bool DialogueSystem::SelectChoice(size_t visibleChoiceIndex, const QuestSystem* quests,
                                  const ActionCallback& onAction) {
    if (!open_) return false;
    const auto choices = GetVisibleChoices(quests);
    if (visibleChoiceIndex >= choices.size()) return false;

    const DialogueChoice chosen = choices[visibleChoiceIndex];
    const std::string prevTree = activeTreeId_;
    const std::string prevNode = activeNodeId_;

    if (chosen.nextNodeId.empty()) {
        Close();
    } else if (!usingDynamicNode_) {
        auto it = trees_.find(activeTreeId_);
        if (it != trees_.end() && FindNodeInTree(it->second, chosen.nextNodeId)) {
            activeNodeId_ = chosen.nextNodeId;
        } else {
            Close();
        }
    } else {
        Close();
    }

    if (onAction && !chosen.actionScriptModule.empty() && !chosen.actionScriptFn.empty()) {
        onAction(DialogueActionEvent{chosen.actionScriptModule, chosen.actionScriptFn,
                                     chosen.actionArg});
    }
    (void)prevTree;
    (void)prevNode;
    return true;
}

bool DialogueSystem::BuildFlexUi(ui::SdfFontAtlas& font, float viewportW, float viewportH,
                                 const ui::UiPointerState& pointer, bool chineseUi,
                                 const QuestSystem* quests,
                                 std::vector<renderer::passes::HudVertex>& outOverlayVerts,
                                 const ActionCallback& onAction) {
    if (!open_) return false;
    const DialogueNode* node = GetCurrentNode();
    if (!node) {
        Close();
        return false;
    }

    const ui::SafeAreaInsets safe{18.0f, 16.0f, 18.0f, 88.0f};
    const std::string& speaker =
        (chineseUi && !node->speakerZh.empty()) ? node->speakerZh : node->speakerEn;
    const std::string& body =
        (chineseUi && !node->textZh.empty()) ? node->textZh : node->textEn;

    auto box = ui::UiCanvas::MakePanel("e16_dialogue_box", ui::FlexDirection::Column,
                                       {0.04f, 0.08f, 0.14f, 0.92f}, 16.0f, 12.0f, 8.0f);
    box.interactive = true;
    box.style.anchor = ui::FlexAnchor::BottomCenter;
    box.style.minWidth = std::min(680.0f, viewportW - 44.0f);
    box.style.borderWidth = 2.0f;
    box.style.borderColor = {0.98f, 0.78f, 0.34f, 0.90f};

    auto hdrRow = ui::UiCanvas::MakePanel("dlg_hdr_row", ui::FlexDirection::Row,
                                          {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
    hdrRow.style.borderWidth = 0.0f;
    hdrRow.style.align = ui::FlexAlign::Center;
    hdrRow.style.justify = ui::FlexJustify::SpaceBetween;

    auto spkLbl = ui::UiCanvas::MakeLabel("dlg_speaker", speaker, 19.0f,
                                          {1.0f, 0.88f, 0.44f, 1.0f});
    spkLbl.style.flexGrow = 1.0f;
    hdrRow.AddChild(std::move(spkLbl));

    auto closeBtn = ui::UiCanvas::MakeButton("dlg_close", chineseUi ? "关闭 [ESC]" : "CLOSE [ESC]",
                                             14.0f, {0.30f, 0.16f, 0.16f, 0.92f});
    hdrRow.AddChild(std::move(closeBtn));
    box.AddChild(std::move(hdrRow));

    // Support explicit '\n' lines cleanly inside the Flex column
    size_t lineStart = 0u;
    uint32_t lineIdx = 0u;
    while (lineStart <= body.size()) {
        const size_t nl = body.find('\n', lineStart);
        const std::string line = (nl == std::string::npos)
                                     ? body.substr(lineStart)
                                     : body.substr(lineStart, nl - lineStart);
        if (!line.empty()) {
            box.AddChild(ui::UiCanvas::MakeLabel("dlg_line_" + std::to_string(lineIdx++), line,
                                                 16.0f, {0.94f, 0.96f, 0.99f, 1.0f}));
        }
        if (nl == std::string::npos) break;
        lineStart = nl + 1u;
    }

    const auto visibleChoices = GetVisibleChoices(quests);
    for (size_t idx = 0u; idx < visibleChoices.size(); ++idx) {
        const auto& ch = visibleChoices[idx];
        const std::string& label =
            (chineseUi && !ch.textZh.empty()) ? ch.textZh : ch.textEn;
        char prefix[16];
        std::snprintf(prefix, sizeof(prefix), "[%zu] ", idx + 1u);
        const ui::UiColor btnBg = (idx == 0u) ? ui::UiColor{0.16f, 0.36f, 0.44f, 0.95f}
                                              : ui::UiColor{0.14f, 0.22f, 0.34f, 0.92f};
        auto btn = ui::UiCanvas::MakeButton("dlg_choice_" + std::to_string(idx),
                                            std::string(prefix) + label, 15.5f, btnBg);
        box.AddChild(std::move(btn));
    }

    bool captured = false;
    std::vector<std::string> clicked;
    ui::UiCanvas::EvaluateAndEmit(box, font, viewportW, viewportH, safe, pointer, outOverlayVerts,
                                  &clicked, &captured);

    for (const auto& cid : clicked) {
        if (cid == "dlg_close") {
            Close();
            break;
        }
        if (cid.rfind("dlg_choice_", 0u) == 0u) {
            const size_t idx = static_cast<size_t>(std::atoi(cid.c_str() + 11));
            (void)SelectChoice(idx, quests, onAction);
            break;
        }
    }
    return captured;
}

void DialogueSystem::ClearAll() {
    Close();
    trees_.clear();
}

}  // namespace engine::gameplay
