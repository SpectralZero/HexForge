// ct_tree.hpp — editable tree over imported Cheat Engine entries (Phase F).
//
// The flat .CT import model is grouped into folders the operator can rename,
// reorder, move between parents, and delete. The tree is pure data (no file or
// process access) so every operation is unit testable, and its invariants are
// explicit: a node's parent exists and is not removed, no node is its own
// ancestor, and an item is never a folder.
//
// Deleting a node deletes its whole subtree. Item removal only affects the tree;
// promoting an item into the live Trainer is a separate, explicit action, so
// editing the tree can never silently touch a running patch.
#pragma once

#include "ct_import.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

struct CtTreeNode {
    int id = -1;
    int parent = -1;          // -1 = the hidden root
    bool folder = false;
    bool removed = false;
    int order = 0;            // sibling index (stable sort key)
    std::string name;         // folder name, or the item's label
    // Leaf payload (when !folder).
    CtCheat item;
};

class CtTreeEditor {
public:
    CtTreeEditor() { reset(); }

    // Drop everything and recreate the hidden root plus one folder holding the
    // import's entries. Returns the folder id.
    int build_from_import(const CtImportResult& result, const std::string& folderName = "Imported");

    int add_folder(int parent, const std::string& name);
    int add_item(int parent, const CtCheat& item);

    bool rename(int id, const std::string& name);
    // Move `id` to be a child of `newParent` at sibling position `newIndex`
    // (clamped). Refuses a folder into its own subtree.
    bool move(int id, int newParent, int newIndex);
    // Convenience reordering within the current parent.
    bool move_up(int id);
    bool move_down(int id);
    // Delete `id` and its whole subtree. The hidden root cannot be deleted.
    bool remove(int id);

    const std::vector<CtTreeNode>& nodes() const { return nodes_; }
    const CtTreeNode* find(int id) const;
    // Live children of `parent` (-1 = root), in sibling order.
    std::vector<int> children_of(int parent) const;
    // Live ids in depth-first order.
    std::vector<int> flatten() const;
    // Live ids of folders only (for a "move to" chooser), depth-first.
    std::vector<int> folders() const;

    bool valid(std::string* error = nullptr) const;

private:
    void reset();
    int order_index(int id) const;

    std::vector<CtTreeNode> nodes_;
    int next_id_ = 1;
};

} // namespace hx
