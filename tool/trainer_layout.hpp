#pragma once

// Trainer window layout (Phase F, trainer UI editor).
//
// An exported trainer draws its cheats in a fixed order today. This describes a
// user-defined arrangement — column count, button size, accent colour, cover image,
// and per-cheat visibility/order — that is stored in the trainer document and
// applied by the runner. It is a plain data model with strict validation, so the
// editor (UI) and the runner (reader) cannot disagree and an invalid layout is
// refused before it is saved into a .exe.
//
// Pure and process-free, so it is unit tested.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hx {

struct TrainerLayout {
    uint32_t version = 1;
    int columns = 1;          // 1..4 cheat buttons per row
    int buttonWidth = 220;    // 80..600 logical px
    int buttonHeight = 34;    // 20..120 logical px
    int spacing = 8;          // 0..40 px between buttons
    uint32_t accent = 0x33A06AFFu;  // RGBA
    std::string headerImageName;    // shown in the editor; the bytes live in the doc
    // Per-cheat placement. `order` sorts display; `hidden` cheats stay in the
    // document (so they can be re-enabled) but are not drawn.
    struct Item {
        size_t cheat = 0;   // index into TrainerDoc.cheats
        int order = 0;
        bool hidden = false;
        bool operator==(const Item&) const = default;
    };
    std::vector<Item> items;

    bool operator==(const TrainerLayout&) const = default;
};

enum class LayoutRefusal {
    None,
    BadVersion,
    BadColumns,
    BadButtonWidth,
    BadButtonHeight,
    BadSpacing,
    ItemOutOfRange,
    DuplicateItem,
    TooManyItems,
};

const char* layout_refusal_name(LayoutRefusal refusal) noexcept;

struct LayoutCheck {
    bool ok = false;
    LayoutRefusal refusal = LayoutRefusal::None;
    std::string error;
};

// Validate a layout against the number of cheats it must describe. Refuses rather
// than saving a layout the runner would have to guess about. A layout with no
// explicit items is valid (means "document order, nothing hidden").
LayoutCheck validate_layout(const TrainerLayout& layout, size_t cheatCount) noexcept;

// Build the default layout for `cheatCount` cheats (one column, document order).
TrainerLayout default_layout(size_t cheatCount);

// Cheat indices in display order, skipping hidden items, one entry per drawn row.
// Items omitted from the layout are appended in document order (so a newly added
// cheat still appears without re-editing the layout).
std::vector<size_t> layout_display_order(const TrainerLayout& layout, size_t cheatCount);

// Indices into layout.items in display order, hidden items included. The editor
// renders rows in exactly this order, so "up"/"down" visibly moves a row.
std::vector<size_t> layout_sorted_items(const TrainerLayout& layout);

// Move the item at display position `position` one slot earlier (delta < 0) or
// later (delta > 0), then renumber every item's `order` to 0..n-1. Hidden flags
// and cheat bindings travel with their item. Returns false when the move would
// leave the list or delta is zero.
bool move_layout_item(TrainerLayout& layout, size_t position, int delta);

} // namespace hx
