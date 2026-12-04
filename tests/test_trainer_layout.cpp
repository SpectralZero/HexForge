// Trainer window layout model: validation and display ordering.
#include "test_trainer.hpp"
#include "../tool/trainer_layout.hpp"
#include "../tool/trainer.hpp"
#include <cstdio>
#include <string>
#include <functional>

void test_trainer_layout(const std::function<void(bool, const std::string&)>& check) {
    using hx::TrainerLayout;

    // Default layout is valid and uses document order.
    {
        auto layout = hx::default_layout(3);
        auto checkr = hx::validate_layout(layout, 3);
        check(checkr.ok, "layout: the default layout validates: " + checkr.error);
        const auto order = hx::layout_display_order(layout, 3);
        check(order == std::vector<size_t>({0, 1, 2}),
              "layout: the default layout displays cheats in document order");
    }

    // Reordering and hiding.
    {
        TrainerLayout layout;
        layout.items = {{2, 0, false}, {0, 1, false}, {1, 2, true}};
        check(hx::validate_layout(layout, 3).ok, "layout: a reordered layout with a hidden item validates");
        const auto order = hx::layout_display_order(layout, 3);
        check(order == std::vector<size_t>({2, 0}),
              "layout: display order follows the layout and skips hidden items");
    }

    // Omitted cheats still appear, after the explicit ones.
    {
        TrainerLayout layout;
        layout.items = {{2, 0, false}};
        check(hx::validate_layout(layout, 3).ok, "layout: a partial layout is valid");
        const auto order = hx::layout_display_order(layout, 3);
        check(order == std::vector<size_t>({2, 0, 1}),
              "layout: cheats missing from the layout are appended in document order");
    }

    // Refusals.
    auto refuse = [&](TrainerLayout layout, size_t count) {
        return !hx::validate_layout(layout, count).ok;
    };
    {
        TrainerLayout l; l.version = 2;
        check(refuse(l, 1), "layout refuses an unsupported version");
    }
    {
        TrainerLayout l; l.columns = 0;
        check(refuse(l, 1), "layout refuses zero columns");
        TrainerLayout g; g.columns = 5;
        check(refuse(g, 1), "layout refuses more than four columns");
    }
    {
        TrainerLayout l; l.buttonWidth = 10;
        check(refuse(l, 1), "layout refuses a too-narrow button");
    }
    {
        TrainerLayout l; l.buttonHeight = 500;
        check(refuse(l, 1), "layout refuses a too-tall button");
    }
    {
        TrainerLayout l; l.spacing = -1;
        check(refuse(l, 1), "layout refuses negative spacing");
    }
    {
        TrainerLayout l; l.items = {{5, 0, false}};
        check(refuse(l, 2), "layout refuses an item pointing past the cheat list");
    }
    {
        TrainerLayout l; l.items = {{0, 0, false}, {0, 1, false}};
        check(refuse(l, 2), "layout refuses a cheat listed twice");
    }
    {
        TrainerLayout l; l.items = {{0,0,false},{1,1,false},{0,2,false}};
        check(refuse(l, 2), "layout refuses too many items for the cheat list");
    }

    // A valid but non-default geometry is accepted.
    {
        TrainerLayout l;
        l.columns = 2; l.buttonWidth = 300; l.buttonHeight = 48; l.spacing = 12;
        l.accent = 0xFF8800FFu;
        l.items = hx::default_layout(4).items;
        check(hx::validate_layout(l, 4).ok, "layout: a two-column custom geometry validates");
    }

    // The layout survives a trainer save/load round trip, so an exported trainer
    // really receives it rather than only the editor holding it in memory.
    {
        hx::TrainerDoc doc;
        doc.title = "T";
        doc.target = "g.exe";
        doc.layout.columns = 3;
        doc.layout.buttonWidth = 260;
        doc.layout.buttonHeight = 40;
        doc.layout.spacing = 6;
        doc.layout.accent = 0x11223344u;
        doc.layout.items = {{2, 0, false}, {0, 1, true}, {1, 2, false}};
        hx::Cheat c;
        snprintf(c.label, sizeof(c.label), "a");
        doc.cheats.push_back(c);
        snprintf(c.label, sizeof(c.label), "b");
        doc.cheats.push_back(c);
        snprintf(c.label, sizeof(c.label), "c");
        doc.cheats.push_back(c);

        const std::string text = hx::serialize_trainer(doc);
        check(!text.empty(), "layout: a doc with a custom layout serialises");
        hx::TrainerDoc back;
        std::string error;
        check(hx::parse_trainer(text, back, &error), "layout: the doc parses back: " + error);
        check(back.layout.columns == 3 && back.layout.buttonWidth == 260 &&
                  back.layout.buttonHeight == 40 && back.layout.spacing == 6 &&
                  back.layout.accent == 0x11223344u && back.layout.items.size() == 3 &&
                  back.layout.items[0].cheat == 2 && back.layout.items[1].hidden,
              "layout: the parsed doc keeps the exact layout");
        const auto order = hx::layout_display_order(back.layout, 3);
        check(order == std::vector<size_t>({2, 1}),
              "layout: the parsed layout yields the same display order");
    }

    // The default layout adds no line, so existing files round-trip unchanged.
    {
        hx::TrainerDoc doc;
        doc.title = "T";
        doc.target = "g.exe";
        hx::Cheat c;
        snprintf(c.label, sizeof(c.label), "a");
        doc.cheats.push_back(c);
        const std::string text = hx::serialize_trainer(doc);
        check(text.find("#LAYOUT=") == std::string::npos,
              "layout: the default layout is omitted from the saved file");
    }
}
