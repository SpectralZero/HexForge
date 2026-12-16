#include "trainer_layout.hpp"

#include <algorithm>
#include <set>

namespace hx {

const char* layout_refusal_name(LayoutRefusal refusal) noexcept {
    switch (refusal) {
        case LayoutRefusal::None: return "none";
        case LayoutRefusal::BadVersion: return "unsupported layout version";
        case LayoutRefusal::BadColumns: return "columns must be 1 to 4";
        case LayoutRefusal::BadButtonWidth: return "button width must be 80 to 600";
        case LayoutRefusal::BadButtonHeight: return "button height must be 20 to 120";
        case LayoutRefusal::BadSpacing: return "spacing must be 0 to 40";
        case LayoutRefusal::ItemOutOfRange: return "layout references a cheat that does not exist";
        case LayoutRefusal::DuplicateItem: return "layout lists the same cheat twice";
        case LayoutRefusal::TooManyItems: return "layout has more items than cheats";
    }
    return "unknown";
}

LayoutCheck validate_layout(const TrainerLayout& layout, size_t cheatCount) noexcept {
    LayoutCheck check;
    auto refuse = [&](LayoutRefusal why) {
        check.ok = false;
        check.refusal = why;
        check.error = layout_refusal_name(why);
        return check;
    };
    if (layout.version != 1) return refuse(LayoutRefusal::BadVersion);
    if (layout.columns < 1 || layout.columns > 4) return refuse(LayoutRefusal::BadColumns);
    if (layout.buttonWidth < 80 || layout.buttonWidth > 600) return refuse(LayoutRefusal::BadButtonWidth);
    if (layout.buttonHeight < 20 || layout.buttonHeight > 120) return refuse(LayoutRefusal::BadButtonHeight);
    if (layout.spacing < 0 || layout.spacing > 40) return refuse(LayoutRefusal::BadSpacing);
    if (layout.items.size() > cheatCount) return refuse(LayoutRefusal::TooManyItems);
    std::set<size_t> seen;
    for (const auto& item : layout.items) {
        if (item.cheat >= cheatCount) return refuse(LayoutRefusal::ItemOutOfRange);
        if (!seen.insert(item.cheat).second) return refuse(LayoutRefusal::DuplicateItem);
    }
    check.ok = true;
    return check;
}

TrainerLayout default_layout(size_t cheatCount) {
    TrainerLayout layout;
    layout.items.reserve(cheatCount);
    for (size_t i = 0; i < cheatCount; ++i) layout.items.push_back({i, (int)i, false});
    return layout;
}

std::vector<size_t> layout_display_order(const TrainerLayout& layout, size_t cheatCount) {
    std::vector<size_t> order;
    std::vector<bool> placed(cheatCount, false);
    // A cheat listed in the layout is "accounted for" even when hidden: an explicit
    // hide must not be undone by the append-unmentioned fallback below.
    std::vector<bool> mentioned(cheatCount, false);

    std::vector<const TrainerLayout::Item*> items;
    items.reserve(layout.items.size());
    for (const auto& item : layout.items)
        if (item.cheat < cheatCount) { items.push_back(&item); mentioned[item.cheat] = true; }
    // Stable sort by `order`, then by cheat index so equal orders are deterministic.
    std::stable_sort(items.begin(), items.end(), [](const auto* a, const auto* b) {
        if (a->order != b->order) return a->order < b->order;
        return a->cheat < b->cheat;
    });
    for (const auto* item : items) {
        if (item->hidden || placed[item->cheat]) continue;
        placed[item->cheat] = true;
        order.push_back(item->cheat);
    }
    // Any cheat the layout never mentions follows, in document order.
    for (size_t i = 0; i < cheatCount; ++i)
        if (!mentioned[i]) order.push_back(i);
    return order;
}

std::vector<size_t> layout_sorted_items(const TrainerLayout& layout) {
    std::vector<size_t> indices(layout.items.size());
    for (size_t i = 0; i < indices.size(); ++i) indices[i] = i;
    std::stable_sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
        if (layout.items[a].order != layout.items[b].order)
            return layout.items[a].order < layout.items[b].order;
        return layout.items[a].cheat < layout.items[b].cheat;
    });
    return indices;
}

bool move_layout_item(TrainerLayout& layout, size_t position, int delta) {
    if (!delta) return false;
    const long count = static_cast<long>(layout.items.size());
    const long target = static_cast<long>(position) + delta;
    if (position >= layout.items.size() || target < 0 || target >= count) return false;
    std::vector<TrainerLayout::Item> ordered;
    ordered.reserve(layout.items.size());
    for (size_t index : layout_sorted_items(layout)) ordered.push_back(layout.items[index]);
    std::swap(ordered[position], ordered[static_cast<size_t>(target)]);
    // Canonical order values keep later edits deterministic and validation cheap.
    for (size_t i = 0; i < ordered.size(); ++i) ordered[i].order = static_cast<int>(i);
    layout.items = std::move(ordered);
    return true;
}

} // namespace hx
