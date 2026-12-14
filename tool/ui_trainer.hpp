// ui_trainer.hpp — Trainer tab plus the trainer document actions shared with
// app.cpp (save/load are also exercised by the self-tests).
#pragma once

#include "trainer.hpp"

#include <string>

struct App;

void draw_trainer_tab(App& app);
bool trainer_doc(const App& app, hx::TrainerDoc& out, std::string* error = nullptr);
bool load_trainer_text(App& app, const std::string& text, std::string* error = nullptr);
void save_trainer(App& app);
