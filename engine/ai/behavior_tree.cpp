#include "engine/ai/behavior_tree.h"

namespace engine::ai {

uint32_t BehaviorTree::AddComposite(BtNodeType type, std::string name,
                                    std::vector<uint32_t> children) {
    const uint32_t idx = static_cast<uint32_t>(nodes_.size());
    Node n{};
    n.type = type;
    n.name = std::move(name);
    n.children = std::move(children);
    nodes_.push_back(std::move(n));
    return idx;
}

uint32_t BehaviorTree::AddInverter(std::string name, uint32_t child) {
    return AddComposite(BtNodeType::Inverter, std::move(name), {child});
}

uint32_t BehaviorTree::AddCondition(std::string name, BtConditionFn fn) {
    const uint32_t idx = static_cast<uint32_t>(nodes_.size());
    Node n{};
    n.type = BtNodeType::Condition;
    n.name = std::move(name);
    n.condFn = std::move(fn);
    nodes_.push_back(std::move(n));
    return idx;
}

uint32_t BehaviorTree::AddAction(std::string name, BtActionFn fn) {
    const uint32_t idx = static_cast<uint32_t>(nodes_.size());
    Node n{};
    n.type = BtNodeType::Action;
    n.name = std::move(name);
    n.actFn = std::move(fn);
    nodes_.push_back(std::move(n));
    return idx;
}

BtStatus BehaviorTree::Tick(BtContext& ctx) const {
    if (root_ >= nodes_.size()) return BtStatus::Failure;
    return EvalNode(root_, ctx);
}

BtStatus BehaviorTree::EvalNode(uint32_t idx, BtContext& ctx) const {
    if (idx >= nodes_.size()) return BtStatus::Failure;
    const Node& node = nodes_[idx];
    switch (node.type) {
        case BtNodeType::Sequence: {
            for (uint32_t c : node.children) {
                const BtStatus s = EvalNode(c, ctx);
                if (s != BtStatus::Success) return s;
            }
            return BtStatus::Success;
        }
        case BtNodeType::Selector: {
            for (uint32_t c : node.children) {
                const BtStatus s = EvalNode(c, ctx);
                if (s != BtStatus::Failure) return s;
            }
            return BtStatus::Failure;
        }
        case BtNodeType::Inverter: {
            if (node.children.empty()) return BtStatus::Failure;
            const BtStatus s = EvalNode(node.children[0], ctx);
            if (s == BtStatus::Success) return BtStatus::Failure;
            if (s == BtStatus::Failure) return BtStatus::Success;
            return BtStatus::Running;
        }
        case BtNodeType::Condition: {
            if (!node.condFn) return BtStatus::Failure;
            return node.condFn(ctx) ? BtStatus::Success : BtStatus::Failure;
        }
        case BtNodeType::Action: {
            if (!node.actFn) return BtStatus::Failure;
            return node.actFn(ctx);
        }
    }
    return BtStatus::Failure;
}

}  // namespace engine::ai
