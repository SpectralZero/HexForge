# Bundled fonts

Both fonts are licensed under the SIL Open Font License 1.1. The full license
text is next to each font:

| File | Font | Source | License |
|---|---|---|---|
| `Inter-Regular.ttf` | Inter | Google Fonts (Inter variable TTF) | `Inter-OFL.txt` |
| `JetBrainsMono-Regular.ttf` | JetBrains Mono | JetBrains/JetBrainsMono `fonts/ttf` | `JetBrainsMono-OFL.txt` |

The Studio loads Inter (14 px) as the UI font and JetBrains Mono (13 px) for
disassembly, hex, Lua/script editors, hook-inspector values and API listings.
`tool/fonts.cpp` resolves this directory relative to the running executable; the
CMake build copies it next to `hexforge_tool.exe` and `hexforge_trainer.exe`. A
missing font file is not fatal — the UI falls back to the built-in ImGui font.
