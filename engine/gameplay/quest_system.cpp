#include "engine/gameplay/quest_system.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace engine::gameplay {

namespace {

std::string EscapeJson(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8u);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

void SkipWs(std::string_view s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
}

bool ParseJsonString(std::string_view s, size_t& i, std::string& out) {
    SkipWs(s, i);
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    out.clear();
    while (i < s.size()) {
        char c = s[i++];
        if (c == '\\' && i < s.size()) {
            char e = s[i++];
            switch (e) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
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

bool ParseJsonInt(std::string_view s, size_t& i, int32_t& out) {
    SkipWs(s, i);
    if (i >= s.size()) return false;
    const size_t start = i;
    if (s[i] == '-') ++i;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
    if (i == start || (i == start + 1u && s[start] == '-')) return false;
    const std::string sub(s.substr(start, i - start));
    out = static_cast<int32_t>(std::strtol(sub.c_str(), nullptr, 10));
    return true;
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

}  // namespace

void QuestSystem::EmitEvent(const QuestEvent& ev) const {
    if (eventCallback_) {
        eventCallback_(ev);
    }
}

QuestRuntime* QuestSystem::FindMutable(std::string_view questId) {
    auto it = quests_.find(std::string(questId));
    return (it != quests_.end()) ? &it->second : nullptr;
}

void QuestSystem::RegisterQuest(QuestDef def) {
    if (def.id.empty()) return;
    const std::string id = def.id;
    if (quests_.find(id) == quests_.end()) {
        questOrder_.push_back(id);
    }
    QuestRuntime rt{};
    rt.def = std::move(def);
    rt.state = QuestState::NotStarted;
    rt.currentStageIndex = 0u;
    quests_[id] = std::move(rt);
    if (trackedQuestId_.empty()) {
        trackedQuestId_ = id;
    }
}

bool QuestSystem::HasQuest(std::string_view questId) const {
    return quests_.find(std::string(questId)) != quests_.end();
}

const QuestRuntime* QuestSystem::GetQuest(std::string_view questId) const {
    auto it = quests_.find(std::string(questId));
    return (it != quests_.end()) ? &it->second : nullptr;
}

const QuestRuntime* QuestSystem::GetTrackedQuest() const {
    if (!trackedQuestId_.empty()) {
        if (const auto* q = GetQuest(trackedQuestId_)) return q;
    }
    for (const auto& id : questOrder_) {
        if (const auto* q = GetQuest(id); q && q->state == QuestState::Active) {
            return q;
        }
    }
    if (!questOrder_.empty()) {
        return GetQuest(questOrder_.front());
    }
    return nullptr;
}

std::vector<const QuestRuntime*> QuestSystem::GetAllQuests() const {
    std::vector<const QuestRuntime*> out;
    out.reserve(questOrder_.size());
    for (const auto& id : questOrder_) {
        if (const auto* q = GetQuest(id)) out.push_back(q);
    }
    return out;
}

bool QuestSystem::StartQuest(std::string_view questId) {
    QuestRuntime* rt = FindMutable(questId);
    if (!rt) return false;
    if (rt->state == QuestState::Active || rt->state == QuestState::Completed) return false;
    rt->state = QuestState::Active;
    rt->currentStageIndex = 0u;
    for (auto& st : rt->def.stages) {
        for (auto& obj : st.objectives) {
            obj.currentCount = 0;
        }
    }
    trackedQuestId_ = rt->def.id;

    QuestEvent ev{};
    ev.kind = QuestEvent::Kind::Started;
    ev.questId = rt->def.id;
    ev.stageIndex = 0u;
    if (!rt->def.stages.empty()) {
        ev.scriptModule = rt->def.stages[0].onEnterScriptModule;
        ev.scriptFn = rt->def.stages[0].onEnterScriptFn;
    }
    EmitEvent(ev);
    return true;
}

bool QuestSystem::SetObjectiveProgress(std::string_view questId, std::string_view objectiveId,
                                       int32_t count) {
    QuestRuntime* rt = FindMutable(questId);
    if (!rt || rt->state != QuestState::Active) return false;
    QuestStage* stage = rt->GetCurrentStage();
    if (!stage) return false;

    bool found = false;
    bool changed = false;
    for (auto& obj : stage->objectives) {
        if (obj.id == objectiveId) {
            const int32_t clamped = std::clamp(count, 0, std::max(1, obj.targetCount));
            if (clamped != obj.currentCount) {
                obj.currentCount = clamped;
                changed = true;
            }
            found = true;
            break;
        }
    }
    if (!found) return false;

    if (changed) {
        QuestEvent upd{};
        upd.kind = QuestEvent::Kind::ObjectiveUpdated;
        upd.questId = rt->def.id;
        upd.stageIndex = rt->currentStageIndex;
        upd.objectiveId = std::string(objectiveId);
        EmitEvent(upd);
    }

    if (stage->IsComplete()) {
        (void)AdvanceStage(questId);
    }
    return true;
}

bool QuestSystem::AddObjectiveProgress(std::string_view questId, std::string_view objectiveId,
                                       int32_t delta) {
    const int32_t cur = GetObjectiveProgress(questId, objectiveId);
    return SetObjectiveProgress(questId, objectiveId, cur + delta);
}

int32_t QuestSystem::GetObjectiveProgress(std::string_view questId,
                                          std::string_view objectiveId) const {
    const QuestRuntime* rt = GetQuest(questId);
    if (!rt) return 0;
    for (const auto& st : rt->def.stages) {
        for (const auto& obj : st.objectives) {
            if (obj.id == objectiveId) return obj.currentCount;
        }
    }
    return 0;
}

bool QuestSystem::AdvanceStage(std::string_view questId) {
    QuestRuntime* rt = FindMutable(questId);
    if (!rt || rt->state != QuestState::Active) return false;

    if (rt->currentStageIndex + 1u < rt->def.stages.size()) {
        ++rt->currentStageIndex;
        QuestEvent ev{};
        ev.kind = QuestEvent::Kind::StageAdvanced;
        ev.questId = rt->def.id;
        ev.stageIndex = rt->currentStageIndex;
        ev.scriptModule = rt->def.stages[rt->currentStageIndex].onEnterScriptModule;
        ev.scriptFn = rt->def.stages[rt->currentStageIndex].onEnterScriptFn;
        EmitEvent(ev);
        return true;
    }
    return CompleteQuest(questId);
}

bool QuestSystem::CompleteQuest(std::string_view questId) {
    QuestRuntime* rt = FindMutable(questId);
    if (!rt || rt->state == QuestState::Completed) return false;
    rt->state = QuestState::Completed;
    if (!rt->def.stages.empty()) {
        rt->currentStageIndex = static_cast<uint32_t>(rt->def.stages.size() - 1u);
        for (auto& st : rt->def.stages) {
            for (auto& obj : st.objectives) {
                obj.currentCount = obj.targetCount;
            }
        }
    }
    QuestEvent ev{};
    ev.kind = QuestEvent::Kind::Completed;
    ev.questId = rt->def.id;
    ev.stageIndex = rt->currentStageIndex;
    EmitEvent(ev);
    return true;
}

bool QuestSystem::FailQuest(std::string_view questId) {
    QuestRuntime* rt = FindMutable(questId);
    if (!rt || rt->state == QuestState::Failed) return false;
    rt->state = QuestState::Failed;
    QuestEvent ev{};
    ev.kind = QuestEvent::Kind::Failed;
    ev.questId = rt->def.id;
    ev.stageIndex = rt->currentStageIndex;
    EmitEvent(ev);
    return true;
}

QuestState QuestSystem::GetState(std::string_view questId) const noexcept {
    const auto* rt = GetQuest(questId);
    return rt ? rt->state : QuestState::NotStarted;
}

uint32_t QuestSystem::GetStageIndex(std::string_view questId) const noexcept {
    const auto* rt = GetQuest(questId);
    return rt ? rt->currentStageIndex : 0u;
}

uint32_t QuestSystem::GetCompletedCount() const noexcept {
    uint32_t c = 0u;
    for (const auto& [_, rt] : quests_) {
        if (rt.state == QuestState::Completed) ++c;
    }
    return c;
}

uint32_t QuestSystem::GetActiveCount() const noexcept {
    uint32_t c = 0u;
    for (const auto& [_, rt] : quests_) {
        if (rt.state == QuestState::Active) ++c;
    }
    return c;
}

void QuestSystem::SetFlag(std::string_view key, std::string_view value) {
    flags_[std::string(key)] = std::string(value);
}

std::string QuestSystem::GetFlag(std::string_view key) const {
    auto it = flags_.find(std::string(key));
    return (it != flags_.end()) ? it->second : std::string{};
}

bool QuestSystem::HasFlag(std::string_view key) const {
    auto it = flags_.find(std::string(key));
    return it != flags_.end() && !it->second.empty() && it->second != "0" && it->second != "false";
}

void QuestSystem::ResetProgress() {
    for (auto& [_, rt] : quests_) {
        rt.state = QuestState::NotStarted;
        rt.currentStageIndex = 0u;
        for (auto& st : rt.def.stages) {
            for (auto& obj : st.objectives) {
                obj.currentCount = 0;
            }
        }
    }
    flags_.clear();
}

void QuestSystem::ClearAll() {
    questOrder_.clear();
    quests_.clear();
    flags_.clear();
    trackedQuestId_.clear();
}

std::string QuestSystem::SerializeStateJson() const {
    std::ostringstream os;
    os << "{\"tracked\":\"" << EscapeJson(trackedQuestId_) << "\",\"quests\":[";
    bool firstQ = true;
    for (const auto& id : questOrder_) {
        const auto* rt = GetQuest(id);
        if (!rt) continue;
        if (!firstQ) os << ",";
        firstQ = false;
        os << "{\"id\":\"" << EscapeJson(rt->def.id) << "\",\"state\":"
           << static_cast<uint32_t>(rt->state) << ",\"stage\":" << rt->currentStageIndex
           << ",\"objectives\":{";
        bool firstO = true;
        for (const auto& st : rt->def.stages) {
            for (const auto& obj : st.objectives) {
                if (!firstO) os << ",";
                firstO = false;
                os << "\"" << EscapeJson(obj.id) << "\":" << obj.currentCount;
            }
        }
        os << "}}";
    }
    os << "],\"flags\":{";
    bool firstF = true;
    for (const auto& [k, v] : flags_) {
        if (!firstF) os << ",";
        firstF = false;
        os << "\"" << EscapeJson(k) << "\":\"" << EscapeJson(v) << "\"";
    }
    os << "}}";
    return os.str();
}

bool QuestSystem::DeserializeStateJson(std::string_view json) {
    size_t i = 0u;
    SkipWs(json, i);
    if (i >= json.size() || json[i] != '{') return false;
    ++i;

    while (i < json.size()) {
        SkipWs(json, i);
        if (i < json.size() && json[i] == '}') {
            ++i;
            return true;
        }
        std::string key;
        if (!ParseJsonString(json, i, key)) return false;
        SkipWs(json, i);
        if (i >= json.size() || json[i] != ':') return false;
        ++i;
        SkipWs(json, i);

        if (key == "tracked") {
            if (!ParseJsonString(json, i, trackedQuestId_)) return false;
        } else if (key == "quests" && i < json.size() && json[i] == '[') {
            ++i;
            while (i < json.size()) {
                SkipWs(json, i);
                if (i < json.size() && json[i] == ']') {
                    ++i;
                    break;
                }
                if (i >= json.size() || json[i] != '{') return false;
                ++i;
                std::string qId;
                int32_t qState = 0;
                int32_t qStage = 0;
                std::unordered_map<std::string, int32_t> objCounts;
                while (i < json.size()) {
                    SkipWs(json, i);
                    if (i < json.size() && json[i] == '}') {
                        ++i;
                        break;
                    }
                    std::string qk;
                    if (!ParseJsonString(json, i, qk)) return false;
                    SkipWs(json, i);
                    if (i >= json.size() || json[i] != ':') return false;
                    ++i;
                    SkipWs(json, i);
                    if (qk == "id") {
                        if (!ParseJsonString(json, i, qId)) return false;
                    } else if (qk == "state") {
                        if (!ParseJsonInt(json, i, qState)) return false;
                    } else if (qk == "stage") {
                        if (!ParseJsonInt(json, i, qStage)) return false;
                    } else if (qk == "objectives" && i < json.size() && json[i] == '{') {
                        ++i;
                        while (i < json.size()) {
                            SkipWs(json, i);
                            if (i < json.size() && json[i] == '}') {
                                ++i;
                                break;
                            }
                            std::string ok;
                            int32_t ov = 0;
                            if (!ParseJsonString(json, i, ok)) return false;
                            SkipWs(json, i);
                            if (i >= json.size() || json[i] != ':') return false;
                            ++i;
                            if (!ParseJsonInt(json, i, ov)) return false;
                            objCounts[ok] = ov;
                            SkipWs(json, i);
                            if (i < json.size() && json[i] == ',') ++i;
                        }
                    } else {
                        SkipJsonValue(json, i);
                    }
                    SkipWs(json, i);
                    if (i < json.size() && json[i] == ',') ++i;
                }
                if (auto* rt = FindMutable(qId)) {
                    rt->state = static_cast<QuestState>(std::clamp(qState, 0, 3));
                    rt->currentStageIndex =
                        rt->def.stages.empty()
                            ? 0u
                            : static_cast<uint32_t>(std::clamp(
                                  qStage, 0, static_cast<int32_t>(rt->def.stages.size() - 1u)));
                    for (auto& st : rt->def.stages) {
                        for (auto& obj : st.objectives) {
                            auto oit = objCounts.find(obj.id);
                            if (oit != objCounts.end()) {
                                obj.currentCount =
                                    std::clamp(oit->second, 0, std::max(1, obj.targetCount));
                            }
                        }
                    }
                }
                SkipWs(json, i);
                if (i < json.size() && json[i] == ',') ++i;
            }
        } else if (key == "flags" && i < json.size() && json[i] == '{') {
            ++i;
            flags_.clear();
            while (i < json.size()) {
                SkipWs(json, i);
                if (i < json.size() && json[i] == '}') {
                    ++i;
                    break;
                }
                std::string fk, fv;
                if (!ParseJsonString(json, i, fk)) return false;
                SkipWs(json, i);
                if (i >= json.size() || json[i] != ':') return false;
                ++i;
                if (!ParseJsonString(json, i, fv)) return false;
                flags_[fk] = fv;
                SkipWs(json, i);
                if (i < json.size() && json[i] == ',') ++i;
            }
        } else {
            SkipJsonValue(json, i);
        }
        SkipWs(json, i);
        if (i < json.size() && json[i] == ',') ++i;
    }
    return true;
}

}  // namespace engine::gameplay
