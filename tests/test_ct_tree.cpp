/*
 * test_ct_tree.cpp — Phase F: editable tree over imported .CT entries.
 *
 * The tree is pure data. These checks pin the invariants the UI relies on:
 * folders group items, move/reorder keeps sibling order, a folder cannot move
 * into its own subtree, deleting removes the whole subtree, and an item is never
 * treated as a folder.
 */
#include "test_trainer.hpp"
#include "../tool/ct_tree.hpp"

#include <algorithm>
#include <string>

static bool contains(const std::vector<int>& v, int id) {
    return std::find(v.begin(), v.end(), id) != v.end();
}

void test_ct_tree(const std::function<void(bool, const std::string&)>& check) {
    hx::CtImportResult imported;
    for (int i = 0; i < 4; ++i) {
        hx::CtCheat c;
        c.description = "cheat " + std::to_string(i);
        c.type = 2;
        c.value = 0x1000 + (uintptr_t)i * 4;
        imported.cheats.push_back(c);
    }
    imported.imported = imported.cheats.size();
    imported.entries = imported.cheats.size();

    hx::CtTreeEditor tree;
    const int root = tree.build_from_import(imported, "RE3");
    check(root > 0 && tree.valid(nullptr), "ct tree: build_from_import makes a valid tree");
    check(tree.children_of(root).size() == 4, "ct tree: the import folder holds all four items");

    const int combat = tree.add_folder(root, "Combat");
    check(combat > 0 && tree.valid(nullptr), "ct tree: a subfolder can be added");
    const auto rootKids = tree.children_of(root);
    check(rootKids.size() == 5 && rootKids.back() == combat,
          "ct tree: a new folder is appended after the existing children");

    // Move two items into Combat.
    const auto items = tree.children_of(root);
    const int item0 = items[0], item1 = items[1];
    check(tree.move(item0, combat, 0) && tree.move(item1, combat, 1),
          "ct tree: items can be moved into a folder");
    check(tree.children_of(combat).size() == 2 && tree.children_of(combat)[0] == item0 &&
          tree.children_of(combat)[1] == item1,
          "ct tree: moved items keep their requested order");
    check(tree.children_of(root).size() == 3, "ct tree: the source folder lost the moved items");
    check(tree.valid(nullptr), "ct tree: still valid after moves");

    // Reorder within a folder.
    check(tree.move_up(item1) && tree.children_of(combat)[0] == item1,
          "ct tree: move_up reorders within the parent");
    check(tree.move_down(item1) && tree.children_of(combat)[1] == item1,
          "ct tree: move_down restores the order");

    // Rename.
    check(tree.rename(combat, "Weapons") && tree.find(combat)->name == "Weapons",
          "ct tree: a folder can be renamed");
    check(!tree.rename(combat, ""), "ct tree: an empty name is refused");

    // A folder cannot move into its own subtree.
    const int sub = tree.add_folder(combat, "Nested");
    check(sub > 0 && !tree.move(combat, sub, 0),
          "ct tree: a folder cannot be moved under its own descendant");
    check(tree.move(combat, -1, 0) && tree.children_of(-1).front() == combat,
          "ct tree: a folder can be moved to the root");
    check(tree.move(combat, root, 0), "ct tree: the folder can be moved back under the import");
    // An item cannot be a parent.
    check(tree.add_folder(item0, "bad") == -1, "ct tree: an item cannot receive child folders");
    check(tree.valid(nullptr), "ct tree: valid after the refused operations");

    // Deleting a folder removes its whole subtree.
    check(tree.remove(combat), "ct tree: a folder can be removed");
    check(tree.find(combat)->removed && tree.find(sub)->removed &&
          tree.find(item0)->removed && tree.find(item1)->removed,
          "ct tree: removing a folder removes its descendants");
    check(!contains(tree.flatten(), combat) && !contains(tree.flatten(), item0),
          "ct tree: removed nodes are absent from the flattened order");
    check(tree.valid(nullptr), "ct tree: valid after removal");

    // Deleting an item only affects the tree; the rest survive.
    const auto remaining = tree.children_of(root);
    check(!remaining.empty() && tree.remove(remaining.front()),
          "ct tree: an item can be removed on its own");
    check(std::count_if(tree.nodes().begin(), tree.nodes().end(),
                        [](const hx::CtTreeNode& n) { return !n.removed && !n.folder; }) >= 1,
          "ct tree: removing one item leaves the others live");

    // Flatten is depth-first and skips removed nodes.
    tree.add_folder(root, "ZZ");
    const auto flat = tree.flatten();
    check(!flat.empty() && flat.front() == root, "ct tree: flatten starts at the top folder");
}
