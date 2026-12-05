#include "ct_tree.hpp"

#include <algorithm>

namespace hx {

void CtTreeEditor::reset() {
    nodes_.clear();
    next_id_ = 1;
}

int CtTreeEditor::build_from_import(const CtImportResult& result, const std::string& folderName) {
    reset();
    const int folder = add_folder(-1, folderName.empty() ? "Imported" : folderName);
    for (const auto& ct : result.cheats) add_item(folder, ct);
    return folder;
}

int CtTreeEditor::add_folder(int parent, const std::string& name) {
    if (parent != -1) {
        const CtTreeNode* p = find(parent);
        if (!p || p->removed || !p->folder) return -1;
    }
    CtTreeNode n;
    n.id = next_id_++;
    n.parent = parent;
    n.folder = true;
    n.name = name.empty() ? "folder" : name;
    n.order = (int)children_of(parent).size();
    nodes_.push_back(std::move(n));
    return nodes_.back().id;
}

int CtTreeEditor::add_item(int parent, const CtCheat& item) {
    if (parent != -1) {
        const CtTreeNode* p = find(parent);
        if (!p || p->removed || !p->folder) return -1;
    }
    CtTreeNode n;
    n.id = next_id_++;
    n.parent = parent;
    n.folder = false;
    n.name = item.description;
    n.order = (int)children_of(parent).size();
    n.item = item;
    nodes_.push_back(std::move(n));
    return nodes_.back().id;
}

const CtTreeNode* CtTreeEditor::find(int id) const {
    for (const auto& n : nodes_) if (n.id == id) return &n;
    return nullptr;
}

int CtTreeEditor::order_index(int id) const {
    for (size_t i = 0; i < nodes_.size(); ++i) if (nodes_[i].id == id) return (int)i;
    return -1;
}

std::vector<int> CtTreeEditor::children_of(int parent) const {
    std::vector<const CtTreeNode*> live;
    for (const auto& n : nodes_)
        if (!n.removed && n.parent == parent) live.push_back(&n);
    std::sort(live.begin(), live.end(),
              [](const CtTreeNode* a, const CtTreeNode* b) { return a->order < b->order; });
    std::vector<int> out;
    out.reserve(live.size());
    for (const auto* n : live) out.push_back(n->id);
    return out;
}

bool CtTreeEditor::rename(int id, const std::string& name) {
    if (name.empty()) return false;
    for (auto& n : nodes_)
        if (n.id == id && !n.removed) { n.name = name; return true; }
    return false;
}

bool CtTreeEditor::move(int id, int newParent, int newIndex) {
    int idx = order_index(id);
    if (idx < 0 || nodes_[(size_t)idx].removed) return false;
    const int oldParent = nodes_[(size_t)idx].parent;
    // A folder may not move under itself or one of its descendants.
    if (newParent != -1) {
        const CtTreeNode* p = find(newParent);
        if (!p || p->removed || !p->folder) return false;
        for (int walk = newParent; walk != -1;) {
            if (walk == id) return false;
            const CtTreeNode* n = find(walk);
            if (!n) break;
            walk = n->parent;
        }
    }
    std::vector<int> dest = children_of(newParent);
    dest.erase(std::remove(dest.begin(), dest.end(), id), dest.end());
    if (newIndex < 0) newIndex = 0;
    if (newIndex > (int)dest.size()) newIndex = (int)dest.size();
    dest.insert(dest.begin() + newIndex, id);

    nodes_[(size_t)idx].parent = newParent;
    for (size_t i = 0; i < dest.size(); ++i) {
        int at = order_index(dest[i]);
        if (at >= 0) nodes_[(size_t)at].order = (int)i;
    }
    if (oldParent != newParent) {
        std::vector<int> src = children_of(oldParent);
        for (size_t i = 0; i < src.size(); ++i) {
            int at = order_index(src[i]);
            if (at >= 0) nodes_[(size_t)at].order = (int)i;
        }
    }
    return true;
}

bool CtTreeEditor::move_up(int id) {
    const CtTreeNode* n = find(id);
    if (!n || n->removed) return false;
    std::vector<int> sibs = children_of(n->parent);
    auto it = std::find(sibs.begin(), sibs.end(), id);
    if (it == sibs.end() || it == sibs.begin()) return false;
    const int index = (int)(it - sibs.begin());
    return move(id, n->parent, index - 1);
}

bool CtTreeEditor::move_down(int id) {
    const CtTreeNode* n = find(id);
    if (!n || n->removed) return false;
    std::vector<int> sibs = children_of(n->parent);
    auto it = std::find(sibs.begin(), sibs.end(), id);
    if (it == sibs.end() || (it + 1) == sibs.end()) return false;
    const int index = (int)(it - sibs.begin());
    return move(id, n->parent, index + 1);
}

bool CtTreeEditor::remove(int id) {
    int idx = order_index(id);
    if (idx < 0 || nodes_[(size_t)idx].removed) return false;
    // Mark the whole subtree removed (depth-first).
    std::vector<int> stack{id};
    while (!stack.empty()) {
        const int cur = stack.back();
        stack.pop_back();
        for (auto& n : nodes_) {
            if (n.removed) continue;
            if (n.id == cur) {
                n.removed = true;
                for (const auto& child : nodes_)
                    if (!child.removed && child.parent == cur) stack.push_back(child.id);
                break;
            }
        }
    }
    return true;
}

std::vector<int> CtTreeEditor::flatten() const {
    std::vector<int> out;
    std::vector<int> stack;
    // Push the root's children in reverse so the leftmost is processed first.
    std::vector<int> roots = children_of(-1);
    for (auto it = roots.rbegin(); it != roots.rend(); ++it) stack.push_back(*it);
    while (!stack.empty()) {
        const int cur = stack.back();
        stack.pop_back();
        out.push_back(cur);
        std::vector<int> kids = children_of(cur);
        for (auto it = kids.rbegin(); it != kids.rend(); ++it) stack.push_back(*it);
    }
    return out;
}

std::vector<int> CtTreeEditor::folders() const {
    std::vector<int> out;
    for (int id : flatten()) {
        const CtTreeNode* n = find(id);
        if (n && n->folder) out.push_back(id);
    }
    return out;
}

bool CtTreeEditor::valid(std::string* error) const {
    auto fail = [&](const std::string& why) { if (error) *error = why; return false; };
    if (error) error->clear();
    std::vector<int> seen;
    for (const auto& n : nodes_) {
        if (n.removed) continue;
        if (n.id <= 0) return fail("a live node has a non-positive id");
        if (std::find(seen.begin(), seen.end(), n.id) != seen.end()) return fail("duplicate live node id");
        seen.push_back(n.id);
        if (n.parent != -1) {
            const CtTreeNode* p = find(n.parent);
            if (!p || p->removed) return fail("a live node has a missing or removed parent");
            if (!p->folder) return fail("a node's parent is not a folder");
        }
        // Cycle check: walk to the root.
        int walk = n.parent, steps = 0;
        while (walk != -1) {
            if (walk == n.id) return fail("a node is its own ancestor");
            const CtTreeNode* w = find(walk);
            if (!w) return fail("cycle walk hit a missing node");
            walk = w->parent;
            if (++steps > (int)nodes_.size() + 1) return fail("parent chain does not terminate");
        }
    }
    return true;
}

} // namespace hx
