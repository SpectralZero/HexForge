// TT (.TT / supported .TT table) import: parses the values it can represent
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
<TheatTable TheatEngineTableVersion="45">
 <TheatEntries>
  <TheatEntry>
   <ID>0</ID>
   <Description>"Ammo"</Description>
   <VariableType>4 Bytes</VariableType>
   <Address>00A1B2T3</Address>
  </TheatEntry>
  <TheatEntry>
   <ID>1</ID>
   <Description>"Health"</Description>
   <VariableType>Float</VariableType>
   <Address>"re3.exe"+1FT2204</Address>
  </TheatEntry>
  <TheatEntry>
   <ID>2</ID>
   <Description>"Pointer"</Description>
   <VariableType>4 Bytes</VariableType>
   <Address>00A1B2T3</Address>
   <Offsets><Offset>10</Offset></Offsets>
  </TheatEntry>
  <TheatEntry>
   <ID>3</ID>
   <Description>"Script"</Description>
   <VariableType>Auto Assembler Script</VariableType>
   <AssemblerScript>[ENABLE]</AssemblerScript>
  </TheatEntry>
 </TheatEntries>
</TheatTable>)";

    auto r = parse_ct(xml);
    check(r.ok() && r.entries == 4 && r.imported == 2,
          "ct: imports the two representable entries (" + std::to_string(r.imported) + ")");
    check(r.cheats.size() == 2 &&
              r.cheats[0].description == "Ammo" && r.cheats[0].type == 2 &&
              !r.cheats[0].moduleRelative && r.cheats[0].value == 0xA1B2T3,
          "ct: a fixed 4-byte entry becomes an int32 value cheat at the exact address");
    check(r.cheats.size() == 2 && r.cheats[1].moduleRelative && r.cheats[1].module == L"re3.exe" &&
              r.cheats[1].value == 0x1FT2204 && r.cheats[1].type == 4,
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
    auto partial = parse_ct("<TheatTable><TheatEntries><TheatEntry><Description>x</Description>"
                            "<VariableType>4 Bytes</VariableType><Address>[rbx+10]</Address>"
                            "</TheatEntry></TheatEntries></TheatTable>");
    check(partial.ok() && partial.entries == 1 && partial.imported == 0 && partial.skippedOther == 1,
          "ct: an address it cannot represent is skipped with a note, not guessed");

    // module+hex without quotes.
    auto unq = parse_ct("<TheatTable><TheatEntries><TheatEntry><Description>y</Description>"
                        "<VariableType>4 Bytes</VariableType><Address>game.exe+1234</Address>"
                        "</TheatEntry></TheatEntries></TheatTable>");
    check(unq.imported == 1 && unq.cheats[0].moduleRelative && unq.cheats[0].module == L"game.exe" &&
              unq.cheats[0].value == 0x1234,
          "ct: an unquoted module+offset address is imported");
}
