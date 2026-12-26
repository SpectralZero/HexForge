// CT (.CT table) import: parses the values it can represent
// faithfully and reports the rest.
#include "test_trainer.hpp"
#include "../tool/ct_import.hpp"
#include <functional>

#include <cstdio>
#include <string>

void test_ct_import(const std::function<void(bool, const std::string&)>& check) {
    using hx::parse_ct;

    // A table with one fixed-address 4-byte value, one module-relative float, one
    // pointer chain and one script. Only the first two are importable.
    const std::string xml = R"(<?xml version="1.0" encoding="utf-8"?>
<CheatTable CheatEngineTableVersion="45">
 <CheatEntries>
  <CheatEntry>
   <ID>0</ID>
   <Description>"Ammo"</Description>
   <VariableType>4 Bytes</VariableType>
   <Address>00A1B2C3</Address>
  </CheatEntry>
  <CheatEntry>
   <ID>1</ID>
   <Description>"Health"</Description>
   <VariableType>Float</VariableType>
   <Address>"re3.exe"+1FC2204</Address>
  </CheatEntry>
  <CheatEntry>
   <ID>2</ID>
   <Description>"Pointer"</Description>
   <VariableType>4 Bytes</VariableType>
   <Address>00A1B2C3</Address>
   <Offsets><Offset>10</Offset></Offsets>
  </CheatEntry>
  <CheatEntry>
   <ID>3</ID>
   <Description>"Script"</Description>
   <VariableType>Auto Assembler Script</VariableType>
   <AssemblerScript>[ENABLE]</AssemblerScript>
  </CheatEntry>
 </CheatEntries>
</CheatTable>)";

    auto r = parse_ct(xml);
    check(r.ok() && r.entries == 4 && r.imported == 2,
          "ct: imports the two representable entries (" + std::to_string(r.imported) + ")");
    check(r.cheats.size() == 2 &&
              r.cheats[0].description == "Ammo" && r.cheats[0].type == 2 &&
              !r.cheats[0].moduleRelative && r.cheats[0].value == 0xA1B2C3,
          "ct: a fixed 4-byte entry becomes an int32 value cheat at the exact address");
    check(r.cheats.size() == 2 && r.cheats[1].moduleRelative && r.cheats[1].module == L"re3.exe" &&
              r.cheats[1].value == 0x1FC2204 && r.cheats[1].type == 4,
          "ct: a module-relative float keeps the module and offset");
    check(r.skippedPointer == 1 && r.skippedScript == 1,
          "ct: pointer chains and scripts are counted as skipped");
    check(!r.notes.empty() && r.notes[0].find("pointer chain") != std::string::npos,
          "ct: a skipped pointer entry is explained");

    // Type mapping.
    check(hx::ct_type_index("Byte") == 0 && hx::ct_type_index("2 Bytes") == 1 &&
              hx::ct_type_index("4 Bytes") == 2 && hx::ct_type_index("8 Bytes") == 3 &&
              hx::ct_type_index("Float") == 4 && hx::ct_type_index("Double") == 5 &&
              hx::ct_type_index("Text") == -1,
          "ct: variable types map to the tool's scan types, unknown types rejected");

    // Not a table at all.
    auto bad = parse_ct("<html>hello</html>");
    check(!bad.ok() && bad.imported == 0, "ct: a non-table file is rejected, not half-imported");

    // Malformed entry address is skipped, not fatal.
    auto partial = parse_ct("<CheatTable><CheatEntries><CheatEntry><Description>x</Description>"
                            "<VariableType>4 Bytes</VariableType><Address>[rbx+10]</Address>"
                            "</CheatEntry></CheatEntries></CheatTable>");
    check(partial.ok() && partial.entries == 1 && partial.imported == 0 && partial.skippedOther == 1,
          "ct: an address it cannot represent is skipped with a note, not guessed");

    // module+hex without quotes.
    auto unq = parse_ct("<CheatTable><CheatEntries><CheatEntry><Description>y</Description>"
                        "<VariableType>4 Bytes</VariableType><Address>game.exe+1234</Address>"
                        "</CheatEntry></CheatEntries></CheatTable>");
    check(unq.imported == 1 && unq.cheats[0].moduleRelative && unq.cheats[0].module == L"game.exe" &&
              unq.cheats[0].value == 0x1234,
          "ct: an unquoted module+offset address is imported");

    // ADR-043: module-relative multi-level pointer chain (<Offsets> stored bottom-to-top in XML).
    {
        const std::string ptrXml = R"(<CheatTable><CheatEntries>
         <CheatEntry>
          <Description>"Player Ammo"</Description>
          <VariableType>4 Bytes</VariableType>
          <Address>"game.exe"+B5934</Address>
          <Offsets>
           <Offset>860</Offset>
           <Offset>14</Offset>
           <Offset>9DC</Offset>
          </Offsets>
         </CheatEntry>
         <CheatEntry>
          <Description>"Negative Offset"</Description>
          <VariableType>Float</VariableType>
          <Address>game.exe+1000</Address>
          <Offsets>
           <Offset>-10</Offset>
           <Offset>20</Offset>
          </Offsets>
         </CheatEntry>
        </CheatEntries></CheatTable>)";
        auto pr = parse_ct(ptrXml);
        check(pr.ok() && pr.imported == 2 && pr.importedPointer == 2 && pr.skippedPointer == 0,
              "ct(ptr): module-relative multi-level pointer chains are imported");
        check(pr.cheats.size() == 2 && pr.cheats[0].isPointer &&
                  pr.cheats[0].module == L"game.exe" && pr.cheats[0].value == 0xB5934 &&
                  pr.cheats[0].offsets.size() == 3 &&
                  pr.cheats[0].offsets[0] == 0x9DC && pr.cheats[0].offsets[1] == 0x14 &&
                  pr.cheats[0].offsets[2] == 0x860,
              "ct(ptr): XML bottom-to-top <Offsets> are reversed into base-to-leaf dereference order");
        check(pr.cheats.size() == 2 && pr.cheats[1].isPointer && pr.cheats[1].type == 4 &&
                  pr.cheats[1].offsets.size() == 2 &&
                  pr.cheats[1].offsets[0] == 0x20 && pr.cheats[1].offsets[1] == -0x10,
              "ct(ptr): signed negative hex offsets are preserved cleanly");
    }

    // ADR-043: depth cap (>16) and malformed hex offset are refused fail-closed.
    {
        std::string deep = "<CheatTable><CheatEntries><CheatEntry><Description>TooDeep</Description>"
                           "<VariableType>4 Bytes</VariableType><Address>game.exe+10</Address><Offsets>";
        for (int i = 0; i < 17; ++i) deep += "<Offset>8</Offset>";
        deep += "</Offsets></CheatEntry><CheatEntry><Description>BadHex</Description>"
                "<VariableType>4 Bytes</VariableType><Address>game.exe+10</Address>"
                "<Offsets><Offset>XYZ</Offset></Offsets></CheatEntry></CheatEntries></CheatTable>";
        auto dr = parse_ct(deep);
        check(dr.ok() && dr.imported == 0 && dr.skippedPointer == 2 && dr.notes.size() == 2,
              "ct(ptr): pointer chains over max depth (16) or with malformed hex are skipped with notes");
    }

    // ADR-065: Tier 1 pure AOB-NOP auto-import + Tier 2A AOB blueprints + Tier 2B symbol fields.
    {
        std::string norm;
        check(hx::ct_normalize_aob("89 41 ? * xx 48 8b 7c", norm) && norm == "89 41 ?? ?? ?? 48 8B 7C",
              "ct(adr065): wildcard variants (?, *, xx) normalize to uppercase hex + ??");
        check(!hx::ct_normalize_aob("?? ?? ?? ??", norm),
              "ct(adr065): all-wildcard AOB pattern is refused");

        const std::string adr065Xml = R"CT(<CheatTable><CheatEntries>
         <CheatEntry>
          <Description>"Infinite Ammo"</Description>
          <AssemblerScript>
// comment with fake aobscanmodule(fake, game.exe, 11 22 33 44)
/* block comment aobscan(fake2, 55 66 77 88) */
[ENABLE]
aobscanmodule(ammo_dec, game.exe, 89 41 20 48 8b ? 24 40)
registersymbol(ammo_dec)
assert(ammo_dec, 89 41 20)
ammo_dec:
  db 90 90 90
[DISABLE]
ammo_dec:
  db 89 41 20
unregistersymbol(ammo_dec)
          </AssemblerScript>
         </CheatEntry>
         <CheatEntry>
          <Description>"Complex Cave 1"</Description>
          <AssemblerScript>
{$lua}
[ENABLE]
aobscanmodule(update_stats, witcher3.exe, c5 fa 11 34 88 83 fb 06 75 17)
alloc(newmem, 2048, update_stats)
update_stats:
  jmp newmem
[DISABLE]
dealloc(newmem)
          </AssemblerScript>
         </CheatEntry>
         <CheatEntry>
          <Description>"Complex Cave 2 (dup AOB)"</Description>
          <AssemblerScript>
[ENABLE]
aobscanmodule(update_stats2, WITCHER3.EXE, C5 FA 11 34 88 83 FB 06 75 17)
update_stats2+4:
  nop
[DISABLE]
          </AssemblerScript>
         </CheatEntry>
         <CheatEntry>
          <Description>"Current Vitality"</Description>
          <VariableType>Float</VariableType>
          <Address>player_ptr</Address>
          <Offsets><Offset>0</Offset></Offsets>
         </CheatEntry>
         <CheatEntry>
          <Description>"Current Stamina"</Description>
          <VariableType>Float</VariableType>
          <Address>[player_ptr]+C</Address>
         </CheatEntry>
        </CheatEntries></CheatTable>)CT";

        auto r65 = parse_ct(adr065Xml);
        check(r65.ok(), "ct(adr065): parses mixed Tier 1 + Tier 2A + Tier 2B table");
        check(r65.importedAobNop == 1 && r65.aobNops.size() == 1 &&
                  r65.aobNops[0].description == "Infinite Ammo" &&
                  r65.aobNops[0].module == "game.exe" &&
                  r65.aobNops[0].aobPattern == "89 41 20 48 8B ?? 24 40" &&
                  r65.aobNops[0].nopLength == 3,
              "ct(adr065): Tier 1 admits pure AOB-NOP with harmless directives and strips comments");
        check(r65.blueprints.size() == 1 &&
                  r65.blueprints[0].aobPattern == "C5 FA 11 34 88 83 FB 06 75 17" &&
                  r65.blueprints[0].usedBy.size() == 2 && r65.blueprints[0].hasLua && r65.blueprints[0].hasAlloc,
              "ct(adr065): Tier 2A deduplicates complex/offset AOB blueprints across entries");
        check(r65.symbolFields.size() == 2 &&
                  r65.symbolFields[0].symbol == "player_ptr" && r65.symbolFields[0].offset == 0 &&
                  r65.symbolFields[0].type == 4 &&
                  r65.symbolFields[1].symbol == "player_ptr" && r65.symbolFields[1].offset == 0xC &&
                  r65.symbolFields[1].derefChain,
              "ct(adr065): Tier 2B extracts dynamic symbol struct fields (both <Offsets> and [sym]+off)");
    }
}
