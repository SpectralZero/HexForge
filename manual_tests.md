# HexForge Manual Test Script — for the Product Owner

Fill this in by hand. You do not need to know how the tool works. Follow one step
at a time. After every step, look at the screen and compare it with the
"Expected" line. Write what you actually saw in the record block at the bottom of
each test.

**If you cannot run a test because something it needs is missing, mark it
BLOCKED and move to the next one. Do not try to work around it.** A blocked test
is a correct result, not a failure.

If any step's Expected does not match what you see:
1. Stop immediately. Do not continue to the next step.
2. Take a screenshot.
3. Record the step number and what you actually saw under "Notes".
4. Mark Overall as **FAIL** (if the tool misbehaved) or **BLOCKED** (if the setup
   was wrong, for example the game was not running).

**How long this takes:** 23 of the 25 tests can be run; 21.2 and 21.7 are
BLOCKED. Running all 23 takes about **4 hours of test time**, and
about **4 hours 50 minutes** once you add starting the game and moving between
tests. That is one long afternoon, or four short sessions — see the plan below.

**Suggested session plan** (do them in this order, and you can stop between any
two):

| Session | Tests | Test time | With setup |
|---|---|---|---|
| 1. Setup and light checks | 19.18, 22.4, 30.7, 31, 33 | 37 min | ~50 min |
| 2. Finding and keeping values | 27, 26, 28, 29a | 65 min | ~70 min |
| 3. Code patching | 23, 24a, 24b, 25a, 25b, 19.12, 30-safety | 67 min | ~1 h 20 min |
| 4. Restart and write values | 29b, 29c, 32 | 33 min | ~45 min |
| 5. Automation | 34, 35, 36, 37 | 38 min | ~55 min |

Test time adds up to 240 minutes (4 h 0 min); the extra is starting the game and
moving between tabs. If a session runs long, stop at a test boundary. Never stop
in the middle of a test.

---

## Summary table

| Test | What it proves | Minutes | Runs after |
|---|---|---|---|
| 19.12 | Two Disasm patches on the same instruction: the second is refused | 10 | 23 |
| 19.18 | A 32-bit game is spotted and the assembler is switched off for it | 5 | none |
| 21.2 | A Lua code cave keeps the game running while you shoot | 20 | BLOCKED (see blockers) |
| 21.7 | The Lua undo line puts the game back to normal | 10 | BLOCKED (see blockers) |
| 22.4 | Switching from Modules to Disasm and Hex works in both directions | 6 | none |
| 23 | Stop the code that changes your ammo, then undo it | 15 | none |
| 24a | Install a detour and revert it | 10 | 23 |
| 24b | A script cave body that changes flags is refused | 6 | none |
| 25a | A refused script cheat never shows ON in the Trainer | 8 | 23 |
| 25b | An exported value-cheat trainer works on your game | 12 | 29b |
| 26 | A pointer path survives a game restart | 25 | none |
| 27 | A big scan pages through results and narrows down | 15 | none |
| 28 | The struct viewer lists fields, follows a pointer, and writes a C++ file | 15 | none |
| 29a | A pointer cheat can be saved to a Trainer file | 10 | 26 |
| 29b | A saved pointer cheat works again after a game restart | 15 | 29a |
| 29c | A pointer cheat can be switched on and off with a function key | 8 | 29b |
| 30.7 | Moving between Scanner, Disasm and Hex keeps the address you picked | 8 | none |
| 30-safety | The tool refuses to switch targets while a patch is on | 8 | 23 |
| 31 | A bad patch script is refused and the game is not touched | 8 | none |
| 32 | Typing an exact number writes exactly that number | 10 | 29b |
| 33 | Opening and writing inside a protected page does not crash the game | 10 | none |
| 34 | Auto-Track finds a value with hotkeys while you play | 10 | none |
| 35 | Make Sig builds a unique wildcard signature | 10 | none |
| 36 | Stick? tells you whether a freeze will work | 8 | 29b |
| 37 | Diagnose recipe reports a broken saved cheat | 10 | 29a or 35 |
| 38 | Replace a game instruction with your own code | 12 | 23 |
| 39 | A big Auto Asm script does not freeze the window | 8 | 23 |
| 40 | Import a Cheat Engine .CT table | 6 | none |
| 41 | Lua REPL with history and error line | 8 | none |
| 42 | Trainer layout reaches the exported .exe | 10 | 25b |
| 43 | Raw detour infinite-ammo trainer survives a restart | 20 | 35 |
| 44 | A Lua scan runs in the background and can be scoped | 10 | 41 |
| 45 | Auto-run a saved Lua script and freeze through a pointer chain | 12 | 41 |
| 46 | Toggle a Lua cheat from the Trainer and in-game overlay | 10 | 41 |
| 47 | Restore a NOP from Lua; CT tree editing; hook inspector | 12 | 41 |
| 48 | Hooking a mid-function instruction does not crash; speedhack | 12 | 42 |
| 49 | Detour hook on a 3-byte setter keeps the original RAX (no crash) | 10 | 42 |

"Runs after" means that test must be done first, because it sets something up.

---

## Session checklist

Before your first test:

- [ ] HexForge is open.
- [ ] The game is running and you are past the main menu, standing in a safe
      place where you can see a number you control (ammo, health, or money).
- [ ] The game is a single-player offline game that you are allowed to modify.
- [ ] You are not in an online match.
- [ ] You know how to take a screenshot and where screenshots are saved.
- [ ] This file is open so you can write in it.

For each test:

- [ ] In HexForge, find the game in the process list on the left.
- [ ] Click the game once so it is highlighted.
- [ ] Click **Attach**.
- [ ] The top of the window shows the game's name, not "(attach a game)".

When you finish all tests:

- [ ] Click **All OFF** in the Trainer tab.
- [ ] For every row in the Disasm tab's **Patches** list, click **revert**.
- [ ] Close the game.
- [ ] Close HexForge.
- [ ] Hand this filled-in file back.

---

## Common problems (not tool bugs)

1. **The tool says "Attach to a target first".**
   You have not attached, or the game closed. Re-select the game and click
   **Attach** again. This is a setup problem, not a failure.

2. **You cannot find the game in the list.**
   Type part of the game's name in the search box above the list. If it is still
   missing, the game may be running as administrator. Close both and start
   HexForge first, then the game.

3. **The number you found is different every time you look.**
   Some games store a display copy and a real copy. Pick the value that changes
   by exactly the amount you changed in game (fire one bullet, the number drops by
   one). If no value follows exactly, stop this test and mark it BLOCKED with
   "could not find a stable value in this game".

4. **You restarted the game and everything says "unresolved".**
   That is expected until you attach and load your saved pointer map or trainer
   file. Follow the steps; do not skip the Load step.

5. **The game closed by itself while using Find Writes.**
   Find Writes uses a Windows feature that can close the game under heavy load.
   The tab warns you and asks you to accept this before it starts. If the game
   closes during a Find Writes step, mark that step's result as what you saw, and
   note "game closed during Find Writes". This is the known Windows limit shown on
   the tab, not a new bug. Do not use Find Writes on a game you cannot restart.

A real tool bug looks like: the tool freezes, shows an error you cannot clear, the
window goes white, a file it said it saved is missing, or the game crashes during
a test that does **not** use Find Writes.

---

## Blockers

- **21.2 and 21.7 cannot be run by you.** They need the in-process runtime
  injected into the game and a Lua script written by an engineer. Mark both
  BLOCKED with "needs engineer setup: runtime injection and Lua script".
- **The Auto Asm script cave and AOB NOP trainer cheat are refused on ordinary
  game code by design.** Tests 24b and 25a expect that refusal; a refusal is
  PASS, not FAIL. Use **NOP this instruction** or **Install detour** for real
  code changes.
- **Every test needs an offline game you are allowed to modify.** If you do not
  have one, mark every game test BLOCKED and run only 19.18.
---

## How to read the two counters you will use most

- **Current** (Trainer tab): the number the game has right now.
- **Value** (Trainer tab): the number the tool will write when you switch the
  cheat on.

If Current and Value are the same, the cheat is doing nothing yet. That is normal
before you tick Freeze.

## Two kinds of code change on a real game

Everything in this file runs against **your own offline game**. Nothing here uses
a fake target.

There are three different ways HexForge can change code. Read this once, because
tests 19.12, 23, 24a, 24b, 25a, 25b and 30-safety use them:

**A. Disasm patch (works on any code, threads stopped).**
In the **Disasm** tab, right-click an instruction and choose **NOP this
instruction**. The tool stops the game's threads, checks none is parked in the
middle of the bytes being replaced, writes, and restarts them, so it cannot be
caught mid-instruction. It lists the change under **Patches**, and **revert**
restores the original bytes through the same safe path. This is the real cheat
for stopping one instruction (for example the one that subtracts ammo).

**B. Detour (copies real instructions into a cave).**
Right-click an instruction and choose **Install detour (patch this code)**.
The tool copies those exact instructions into a cave nearby and jumps there,
then back. Because it copies the original instructions, behaviour does not
change yet; it is a safe base you can build on. It refuses, with a reason, when
the instruction is a branch/call or reads data by RIP-relative address, because
moving those would change what they point at.

**C. Auto Asm script cave (refused on ordinary game code, on purpose).**
The **Auto Asm** tab applies a script you write. That publisher only admits one
exact function shape (a tiny `mov eax, <number>; ret`), because a script can
write instructions that clobber flags or the stack. On real game code **Enable
refuses with a clear message and writes nothing**. That refusal is correct; tests
24b and 25a check it.
---
# TEST 19.12: Two Disasm patches on the same instruction are refused

**Purpose:** Proves the tool will not stack a second patch on an instruction that
is already patched, and that the first one stays intact.

**Prerequisites:**
- The game is running, in game, and you can fire a weapon.
- HexForge is attached to the game.
- You have a code instruction to patch (test 23 finds one). If not, mark BLOCKED
  with "no code site found".

**Expected duration:** 10 minutes

**Steps:**

1. Follow test 23 steps 1-5 to reach the instruction that changes your ammo, and
   note its address: __________.
   Expected: the Disasm tab shows that instruction.

2. Right-click that instruction and click **NOP this instruction**.
   Expected: the instruction row changes, and the **Patches** list gains one
   entry with the address.

3. Right-click the **same** instruction again and click **NOP this instruction**.
   Expected: a message appears saying the patch is refused because the address is
   already patched.

4. Look at the **Patches** list.
   Expected: there is still exactly **one** entry for that address, not two.

5. In the **Patches** list, click **revert** on that entry.
   Expected: the entry disappears and the original instruction is shown again.

**PASS if:** the second patch was refused and the list never had two entries for
one address.

**FAIL if:** the second patch is accepted, or the list shows two entries.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---
# TEST 19.18: A 32-bit game is spotted and the assembler is switched off

**Purpose:** Proves the tool recognises a 32-bit game and disables code
generation rather than writing wrong code.

**Prerequisites:**
- A **genuine** 32-bit program is available. Use this one, which is 32-bit on
  every 64-bit Windows:
  `C:\Windows\SysWOW64\attrib.exe`
  Do **not** use `C:\Windows\SysWOW64\notepad.exe`. On current Windows that file
  is a launcher that starts the 64-bit Notepad app, so the tool would correctly
  say 64-bit and the test would look like a failure when it is not.
- HexForge is open but not attached to anything.
- To start it: open Windows Explorer, go to `C:\Windows\SysWOW64`, and
  double-click **attrib.exe**. It may open a black window that closes quickly;
  if it does, launch it from a Command Prompt with `attrib.exe /?` so it stays
  open long enough to attach. You do not need a game.

**Expected duration:** 5 minutes

**Steps:**

1. Click the process list on the left and type `attrib` in the search box.
   Expected: a process named **attrib.exe** appears.

2. Click **attrib.exe** once.
   Expected: the row is highlighted.

3. Click **Attach**.
   Expected: the top of the window shows **attrib.exe**.

4. Click the **Auto Asm** tab.
   Expected: a red message appears that starts "This target is a 32-bit (x86)
   process." and says Check/Enable are disabled.

5. Look at the **Enable (apply)** and **Check (no writes)** buttons.
   Expected: both buttons are greyed out and do not respond when you click them.

6. Click the **Modules** tab and click **Refresh**.
   Expected: a list of modules appears with Base and Size numbers, and
   **attrib.exe** is one of them.

7. Click **Attach** again on **attrib.exe** in the left list.
   Expected: the log says "already attached to this process" and the red warning
   is still on the Auto Asm tab.

**PASS if:** the red 32-bit message is shown, both buttons stay greyed out, and
**attrib.exe** is listed in Modules.

**FAIL if:** the message is missing, a button works, or the tool offers to build
code anyway.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 21.2: Lua code cave while you shoot

**Purpose:** Proves a Lua-installed code cave keeps the game running while you
use the weapon.

**Prerequisites:**
- **BLOCKED for a non-engineer.** This test needs the in-process runtime injected
  into the game and a Lua script written by an engineer. Do not attempt it.
- Mark it BLOCKED with the reason below and move to 22.4.

**Expected duration:** 20 minutes (not to be run)

**Steps:**

1. Write here why it cannot run.
   Expected: the reason "needs engineer setup: runtime injection and Lua script".

**PASS if:** not applicable while blocked.

**FAIL if:** not applicable while blocked.

**Record your result here:**
```
Step 1 observed: ___
Overall: BLOCKED
Screenshot or log path (if any): ___
Notes: needs engineer setup: runtime injection and Lua script
```

---

# TEST 21.7: Lua undo line restores the game

**Purpose:** Proves the documented Lua undo line puts the game back to normal.

**Prerequisites:**
- **BLOCKED for a non-engineer,** for the same reason as 21.2.
- Mark BLOCKED and move on.

**Expected duration:** 10 minutes (not to be run)

**Steps:**

1. Write here why it cannot run.
   Expected: the reason "needs engineer setup: runtime injection and Lua script".

**PASS if:** not applicable while blocked.

**FAIL if:** not applicable while blocked.

**Record your result here:**
```
Step 1 observed: ___
Overall: BLOCKED
Screenshot or log path (if any): ___
Notes: needs engineer setup: runtime injection and Lua script
```

---

# TEST 22.4: Switching Modules to Disasm and Hex in both directions

**Purpose:** Proves the address you pick in Modules carries over to Disasm and
Hex, and that you can switch back again.

**Prerequisites:**
- HexForge is attached to the game.
- The game is running.

**Expected duration:** 6 minutes

**Steps:**

1. Click the **Modules** tab.
   Expected: a list of modules with a **Module** column and a **Size** column.

2. Click the module named after the game's main program (usually the one with the
   biggest Size).
   Expected: the module row is highlighted and a list of exported functions
   appears below with a **Disasm** and a **Hex** button on each row.

3. Click **Disasm** on the first exported function.
   Expected: the **Disasm** tab opens and shows instructions, and its address box
   is filled with a number.

4. Click the **Modules** tab.
   Expected: your module is still selected and the function list is still there.

5. Click **Hex** on the same function row.
   Expected: the **Hex** tab opens at that same address and shows a grid of bytes.

6. Click the **Disasm** tab, then the **Hex** tab, then the **Disasm** tab again.
   Expected: each tab shows the same address it showed before, and no tab is
   blank.

7. Click the **Modules** tab and click **Refresh**.
   Expected: the module count is the same or slightly different, and the tool does
   not jump to a different tab by itself.

**PASS if:** steps 3, 5 and 6 all show the address you chose, in both directions.

**FAIL if:** a tab opens at zero or at a different address, a tab is blank, or the
tool switches tabs on its own.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 23: Stop the code that changes your ammo, then undo it

**Purpose:** Proves you can find the instruction that changes a value, patch it so
the change stops, and revert it — a real, working cheat on your game.

**Prerequisites:**
- The game is running, in game, and you can fire a weapon and watch the ammo.
- HexForge is attached to the game.
- **Find Writes is opt-in and can close your game.** The tab shows a warning and
  asks you to tick a box before Start watching works. Read it. Use a game you can
  restart.
- You know your current ammo number.

**Expected duration:** 15 minutes

**Steps:**

1. Click the **Scanner** tab, choose **int32** in the **type** box, type your
   ammo number in **value**, and click **First Scan**.
   Expected: a results table appears with a match count.

2. Fire one shot, then type the new ammo number in **value**, choose **exact**
   next to **Next Scan**, and click **Next Scan**.
   Expected: the match count goes down.

3. Repeat step 2 until five or fewer results remain.
   Expected: a short list.

4. Right-click the first result and click **Copy address**.
   Expected: the menu closes.

5. Click the **Find Writes** tab, paste the address into the address box, tick
   the risk box, and click **Start watching**.
   Expected: the tab shows it is watching.

6. Fire one shot in the game.
   Expected: the hits table shows at least one row (the code that ran when the
   ammo changed).

7. Click **Stop**.
   Expected: watching stops.

8. On the first hit row, click **Disasm**.
   Expected: the **Disasm** tab opens near the instruction that changed the ammo.

9. Write the instruction text here: __________.
   Expected: one line of assembly, for example `sub [rcx+14], eax`.

10. Right-click that instruction and click **NOP this instruction**.
    Expected: the **Patches** list shows one entry with the address.

11. Go to the game and fire three shots.
    Expected: the ammo no longer goes down (it stays where it was, or stops
    dropping).

12. Return to HexForge, click **revert** in the **Patches** list.
    Expected: the entry disappears.

13. Go to the game and fire one shot.
    Expected: the ammo goes down by one again, as normal.

**PASS if:** the ammo stopped dropping while patched and dropped again after
revert.

**FAIL if:** the ammo never stops dropping, the patch cannot be reverted, or the
game closes and does not restart cleanly.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Step 9 observed: ___
Step 10 observed: ___
Step 11 observed: ___
Step 12 observed: ___
Step 13 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---
# TEST 24a: Install a detour and revert it

**Purpose:** Proves the tool can move the real instructions at a code site into a
cave and jump to them, with the game running, and put everything back.

**Prerequisites:**
- The game is running, in game.
- HexForge is attached.
- You have the address of a real game instruction (test 23 step 9).

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Disasm** tab, type the instruction address into the address box,
   and click **Disassemble**.
   Expected: instructions appear.

2. Right-click the first instruction and click **Install detour (patch this
   code)**.
   Expected: either it installs, or a message explains why this particular
   instruction cannot be moved. If it refuses, write the reason here and mark
   this test BLOCKED with that reason: __________.

3. If it installed, click the **Disasm** tab and look at the **Patches** list.
   Expected: one entry that says **detour** with the address and a cave address.

4. Go to the game and play for about thirty seconds.
   Expected: the game runs normally; a detour copies the original instructions,
   so behaviour does not change yet, and the game must not crash.

5. Return to HexForge and click **revert** on the detour entry.
   Expected: the entry disappears.

6. Go to the game and play again briefly.
   Expected: the game still runs normally.

**PASS if:** the detour installed (or refused with a stated reason), the game ran
throughout, and revert cleared the entry.

**FAIL if:** the game crashes, the entry cannot be reverted, or a refusal gives no
reason.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 24b: A script cave body that changes flags is refused

**Purpose:** Proves the tool refuses a cave body that could change CPU flags, and
changes nothing in your game.

**Prerequisites:**
- HexForge is attached to the game.
- Any real game instruction address (test 23 step 9).

**Expected duration:** 6 minutes

**Steps:**

1. Click the **Auto Asm** tab and click **Clear**.
   Expected: the script box is empty.

2. Type this, replacing `ADDRESS` with your real game instruction address:

   ```
   [ENABLE]
   alloc(newmem,16,ADDRESS)
   newmem:
   add eax, 1
   jmp returnhere
   ADDRESS:
   jmp newmem
   returnhere:
   [DISABLE]
   ```

   Expected: the text is exactly in the box.

3. Click **Check (no writes)**.
   Expected: a red error appears and includes the words **leaf body**.

4. Click **Enable (apply)**.
   Expected: an error appears and the status does not say enabled.

5. Go to the game and fire one shot.
   Expected: the ammo goes down by one; nothing was changed.

**PASS if:** steps 3 and 4 were refused with the leaf-body message and the game
behaved normally.

**FAIL if:** the script is applied, or the game misbehaves.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---
# TEST 25a: A script cheat is refused, and the Trainer does not pretend it is ON

**Purpose:** Proves the Trainer reports a refused script honestly instead of
showing ON when nothing was applied.

**Prerequisites:**
- HexForge is attached to the game.
- A real game instruction address (test 23 step 9).

**Expected duration:** 8 minutes

**Steps:**

1. Click the **Auto Asm** tab, set the name box to `realscript`, and type the
   cave script from test 24a (with your real address) into the big box.
   Expected: the name reads `realscript` and the script is in the box.

2. Click **Add to Trainer**.
   Expected: a message says the script was added, and `realscript` appears in the
   Trainer tab.

3. Click the **Trainer** tab.
   Expected: the `realscript` row has **script** in **Type** and **off** in
   **Current**.

4. Tick the **Freeze** box on the `realscript` row.
   Expected: a message/log line reports that the script could not be applied
   (the same refusal as Enable), and **Current** does **not** say ON.

5. Look at the **Current** column again.
   Expected: it shows **off** (or an error), never ON.

6. Go to the game and fire one shot.
   Expected: the game runs normally.

**PASS if:** the row never shows ON, a refusal is reported, and the game is
unchanged.

**FAIL if:** the row shows ON, or the game is changed.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---
# TEST 25b: An exported trainer with a value cheat works on your game

**Purpose:** Proves a trainer you export really works as a standalone program
against your game, using a value cheat (which the tool fully supports).

**Prerequisites:**
- Test 29b is done, so you have a working value or pointer cheat row in the
  Trainer.
- The game is running and you are in game.
- HexForge is attached.

**Expected duration:** 12 minutes

**Steps:**

1. Click the **Trainer** tab and make sure your working row has a **Value**
   different from the game's current number.
   Expected: the Value box shows your number.

2. Click **Save**.
   Expected: a message says the Trainer was saved.

3. Click **Export Trainer (.exe)**.
   Expected: a save dialog appears.

4. Choose your Desktop and click **Save**.
   Expected: a message shows the saved .exe path.

5. Write the full path here: __________.
   Expected: a path ending in `.exe`.

6. Click **All OFF** and close HexForge.
   Expected: HexForge closes; the game keeps running.

7. Open the folder from step 4 and double-click the exported .exe.
   Expected: a small trainer window opens with your cheat row.

8. In that window, attach to your game if it asks (pick the game's process).
   Expected: the trainer attaches and the row shows a live **Current** number.

9. Tick the row's box (or press its hotkey) to switch the cheat on.
   Expected: the box ticks / the row shows ON.

10. Go to the game and look at the number.
    Expected: the number becomes the Value you set.

**PASS if:** the exported program attached to your game and changed the number.

**FAIL if:** the .exe does not open, cannot attach, or the number does not change.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Step 9 observed: ___
Step 10 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---
# TEST 26: A pointer path survives a game restart

**Purpose:** Proves the pointer scanner finds a path that still works after the
game is restarted.

**Prerequisites:**
- The game is running and you have a number you control (ammo, health or money).
- HexForge is attached.
- You can close and reopen the game.

**Expected duration:** 25 minutes

**Steps:**

1. Click the **Scanner** tab, choose **int32**, type your current ammo number, and
   click **First Scan**.
   Expected: a match count and a results table.

2. Fire one shot, type the new number, choose **exact**, click **Next Scan**.
   Expected: fewer matches.

3. Repeat step 2 until five or fewer results remain.
   Expected: a short list.

4. Right-click the first result and click **Pointer scan**.
   Expected: the **Pointer Scan** tab opens and its address box is filled.

5. Click **Normal (d4, 0x1000)**.
   Expected: the depth and max offset sliders move to 4 and 4096.

6. Click **Scan**.
   Expected: a progress bar moves, the window stays usable, and later a list of
   paths appears.

7. Write the number of paths here: __________.
   Expected: a number greater than zero.

8. Click **Save map**, choose your Desktop, name it `ammo`, and click **Save**.
   Expected: a message says the pointer map was saved.

9. Close the game completely.
   Expected: the game window is gone.

10. Reopen the game and load your save so you are in game again.
    Expected: you can see your ammo number.

11. In HexForge, click the game in the process list and click **Attach**.
    Expected: the top of the window shows the game's name again.

12. Click the **Pointer Scan** tab and click **Load map**, choose the `ammo`
    file from your Desktop, and click **Open**.
    Expected: a message says the map was loaded and a list of paths appears.

13. Click **Revalidate**.
    Expected: a progress bar runs and then a status line appears with a number of
    paths that still resolve.

14. Tick **only working**.
    Expected: the list shows only paths, and at least one path remains.

**PASS if:** at least one path is still listed after step 13 and the scan from step
6 found paths.

**FAIL if:** step 13 finds zero paths, the saved file is missing, or the tool
errors on Load.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Step 9 observed: ___
Step 10 observed: ___
Step 11 observed: ___
Step 12 observed: ___
Step 13 observed: ___
Step 14 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 27: A big scan pages through results and narrows down

**Purpose:** Proves the scanner handles a large result set and lets you page
through it.

**Prerequisites:**
- The game is running, in game, with a number you control.
- HexForge is attached.

**Expected duration:** 15 minutes

**Steps:**

1. Click the **Scanner** tab, choose **int32**, and type your current ammo number.
   Expected: the type and value are set.

2. Click **First Scan**.
   Expected: a large match count appears (often tens of thousands) and a results
   table fills.

3. Click inside the results table and scroll down with the mouse wheel.
   Expected: the list scrolls smoothly and the window does not freeze.

4. Fire one shot and note the new ammo number: __________.
   Expected: the number is one lower.

5. Type the new number in **value**, choose **exact**, and click **Next Scan**.
   Expected: the count drops by a large amount.

6. Scroll the results again.
   Expected: the list is shorter than before and still scrolls.

7. Click **Reset**.
   Expected: the table clears and the status says cleared.

8. Click **First Scan (unknown)**.
   Expected: a progress bar runs and then a large count appears.

9. Fire one shot, choose **decreased**, click **Next Scan**.
   Expected: the count drops and the list is usable.

**PASS if:** the large scans complete, the table scrolls, and each Next Scan
reduces the count.

**FAIL if:** the window freezes, the tool crashes, or a scan produces no count.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Step 9 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 28: The struct viewer lists fields, follows a pointer and writes a C++ file

**Purpose:** Proves the struct viewer lays out an object, follows a pointer, and
writes a C++ header file.

**Prerequisites:**
- The game is running, in game, with a number you control.
- HexForge is attached.
- A scan with at least one result (do test 27 steps 1-2 if you have none).

**Expected duration:** 15 minutes

**Steps:**

1. Click the **Scanner** tab and find one result row.
   Expected: the results table has at least one row.

2. Right-click that result and click **Copy address**.
   Expected: the menu closes.

3. Click the **Struct** tab.
   Expected: a **base address (hex)** box and an **Analyze** button.

4. Click the base address box, press **Ctrl+V**, then press **Delete** to remove
   any characters after the address.
   Expected: the box contains one hexadecimal address.

5. Click **Analyze**.
   Expected: a table of rows appears with an **Offset** column and a **Type**
   column.

6. Write the number of rows here: __________.
   Expected: a number greater than zero.

7. Click **+ field**.
   Expected: one more row is added to the table.

8. Click the **Name** box of the new row and type `testfield`.
   Expected: the row's name reads `testfield`.

9. Click **Save layout**, choose your Desktop, name it `layout`, and click
   **Save**.
   Expected: a message says the layout was saved.

10. Click **Export C++**.
    Expected: a message says a header file was written, and the status line names
    the file.

11. Write the file name here: __________.
    Expected: a name ending in `.h`.

12. Open the folder where HexForge is installed and look for that file.
    Expected: the file exists and opens in Notepad, and contains the words
    `static_assert` and `offsetof`.

13. Click **Analyze** again.
    Expected: the table returns to the analysed field list, and `testfield` is
    gone (Analyze rebuilds it).

**PASS if:** Analyze produced rows, the C++ file exists and contains
`static_assert` and `offsetof`.

**FAIL if:** Analyze produces no rows, the file is missing, or the file does not
contain those words.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Step 9 observed: ___
Step 10 observed: ___
Step 11 observed: ___
Step 12 observed: ___
Step 13 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 29a: A pointer cheat is saved to a Trainer file

**Purpose:** Proves a pointer-path cheat is stored in the Trainer file.

**Prerequisites:**
- Test 26 is done, so the Pointer Scan tab has working paths.
- HexForge is attached and the game is running.

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Pointer Scan** tab.
   Expected: a list of paths.

2. Click the first path row.
   Expected: the row is highlighted.

3. Click the **Add to Trainer** button on that path row.
   Expected: a message says it was added, and the Trainer tab now has a row.

4. Click the **Trainer** tab.
   Expected: the new row shows a **Type** of int32 (or your chosen type) and an
   address that is not the word "unresolved".

5. Click the **Name** box of that row and type `ptrtest`.
   Expected: the name reads `ptrtest`.

6. Click **Save**.
   Expected: a message says the Trainer was saved.

7. Click **Load** and open the file you just saved.
   Expected: a message says the Trainer was loaded and the `ptrtest` row is still
   there.

**PASS if:** the row is present before and after Save and Load.

**FAIL if:** the row disappears after Load, or the tool errors on Save.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 29b: The saved pointer cheat works after a game restart

**Purpose:** Proves a saved pointer cheat reconnects to the right number after the
game is restarted.

**Prerequisites:**
- Test 29a is done, so `ptrtest` is saved in a Trainer file.
- The game is running and you can see your ammo number.
- HexForge is attached.

**Expected duration:** 15 minutes

**Steps:**

1. Close the game completely.
   Expected: the game window is gone.

2. Reopen the game and load your save.
   Expected: you are in game and can see your ammo number.

3. Write your ammo number here: __________.
   Expected: a whole number.

4. In HexForge, click the game in the process list and click **Attach**.
   Expected: the top shows the game's name.

5. Click the **Trainer** tab and click **Load**, then open your saved Trainer
   file.
   Expected: the `ptrtest` row is present and its **Current** column shows a
   number, not `unresolved`.

6. Click the **Value** box of the `ptrtest` row and type a new number one higher
   than your ammo in step 3.
   Expected: the box shows the new number.

7. Click **Set** on that row.
   Expected: the message area shows no error, and the **Current** column comes
   close to the number you typed.

8. Go to the game and look at your ammo.
   Expected: the ammo now shows the number you typed, or very close to it.

**PASS if:** the cheat resolved after restart and the game's number changed.

**FAIL if:** the row stays `unresolved` after attaching, or Set reports an error.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 29c: The pointer cheat switches with a function key

**Purpose:** Proves a Trainer cheat can be switched on and off with a function
key.

**Prerequisites:**
- Test 29b is done, so `ptrtest` is loaded and working.
- The game is running.
- You are in game, not in a menu.

**Expected duration:** 8 minutes

**Steps:**

1. Click the **Trainer** tab and find the `ptrtest` row.
   Expected: the row is visible with a **Key** column reading **none**.

2. Click the **Key** box on that row and choose **F1**.
   Expected: the Key box reads **F1**.

3. Click the **Mode** box on that row and choose **Toggle**.
   Expected: the Mode box reads **Toggle**.

4. Click the **Value** box and type a number you will recognise, for example
   `999`.
   Expected: the box reads `999`.

5. Go to the game and press **F1** once.
   Expected: the game's number becomes `999` or close to it.

6. Return to HexForge and look at the **Freeze** box on the `ptrtest` row.
   Expected: the box is ticked.

7. Go back to the game and press **F1** again.
   Expected: the number stops being forced; fire or spend once and the number
   changes again.

8. Return to HexForge and look at the **Freeze** box.
   Expected: the box is clear.

**PASS if:** the Freeze box ticks on the first F1 and clears on the second, and the
game's number follows.

**FAIL if:** F1 does nothing, the box never clears, or the game closes.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 30.7: Moving between Scanner, Disasm and Hex keeps your address

**Purpose:** Proves that choosing an address in one tab carries it to the others,
so you do not lose your place.

**Prerequisites:**
- HexForge is attached and the game is running.
- A scan with at least one result.

**Expected duration:** 8 minutes

**Steps:**

1. Click the **Scanner** tab, choose **int32**, type your ammo number, click
   **First Scan**.
   Expected: a results table.

2. Right-click the first result and click **Disassemble**.
   Expected: the **Disasm** tab opens and shows instructions at that address.

3. Write the Disasm address here: __________.
   Expected: a hexadecimal address.

4. Click the **Scanner** tab, right-click the same result, and click **Browse in
   Hex**.
   Expected: the **Hex** tab opens at the same address.

5. Click the Hex address box and look at the number in it.
   Expected: it is the same address you wrote in step 3.

6. Click the **Disasm** tab and look at its address box.
   Expected: it still shows the same address.

7. Click the **Scanner** tab, right-click a different result, and click
   **Pointer scan**.
   Expected: the **Pointer Scan** tab opens with that different address filled
   in.

8. Click the **Disasm** tab.
   Expected: the Disasm address box still shows the address from step 3, not the
   one from step 7.

**PASS if:** each tab shows the address that was chosen for it, and choosing a new
address in one tab does not disturb another tab.

**FAIL if:** a tab shows zero, a blank, or the wrong address.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 30-safety: The tool refuses to switch targets while a patch is on

**Purpose:** Proves the tool will not leave a patched game and attach to a
different process, which would leave the patch running with nobody watching.

**Prerequisites:**
- The game is running and HexForge is attached.
- A Disasm patch is applied (test 23 steps 1-10), so the **Patches** list has one
  entry.
- A second program is running, for example Notepad.

**Expected duration:** 8 minutes

**Steps:**

1. Confirm the **Disasm** tab's **Patches** list has one entry.
   Expected: one entry with your game instruction address.

2. In the process list on the left, click **Notepad** once.
   Expected: Notepad is highlighted.

3. Click **Attach**.
   Expected: an error appears and the words include **disable active code
   patches** and **before switching**.

4. Click the **Disasm** tab.
   Expected: the tool is still attached to your game (its name at the top), and
   the patch is still listed.

5. Click **revert** on the patch.
   Expected: the Patches list is empty.

6. Click Notepad in the process list and click **Attach**.
   Expected: the top of the window now shows Notepad.

7. Click your game in the process list and click **Attach**.
   Expected: the top shows your game again.

**PASS if:** step 3 is refused while patched and step 6 succeeds after revert.

**FAIL if:** the tool switches targets while patched, or refuses after revert.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---
# TEST 31: A bad patch script is refused and the game is not touched

**Purpose:** Proves a script with a mistake is refused and nothing is written to
the game.

**Prerequisites:**
- HexForge is attached and the game is running.
- You are in game and can see your ammo number.

**Expected duration:** 8 minutes

**Steps:**

1. Write your ammo number here: __________.
   Expected: a whole number.

2. Click the **Auto Asm** tab and click **Clear**.
   Expected: the script box is empty.

3. Type this script exactly:

   ```
   [ENABLE]
   alloc(newmem,16)
   newmem:
   nonsensical_instruction 1, 2, 3
   [DISABLE]
   ```

   Expected: the text is in the box.

4. Click **Check (no writes)**.
   Expected: a red error message appears that names the bad line and says
   something like "unknown instruction" or "error".

5. Click **Enable (apply)**.
   Expected: the same kind of red error appears, and the status does **not** say
   enabled.

6. Click the **Disasm** tab.
   Expected: the **Patches** list is empty.

7. Go to the game, fire one shot, and look at your ammo.
   Expected: the number goes down by one, exactly as the game normally does.

8. Return to HexForge and click the **Hex** tab, type your ammo address if you
   have it, and look at the byte.
   Expected: the Hex tab shows numbers, not an error.

**PASS if:** steps 4 and 5 both refused, the Patches list stayed empty, and the
game behaved normally.

**FAIL if:** the script is applied, the Patches list gains an entry, or the game
misbehaves.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 32: Typing an exact number writes exactly that number

**Purpose:** Proves the tool writes the exact value you type, and refuses text
that is not a number.

**Prerequisites:**
- Test 29b is done, so a working pointer cheat row exists.
- HexForge is attached and the game is running.

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Trainer** tab and find your working row.
   Expected: the row's **Current** column shows a number.

2. Click the **Value** box on that row, clear it, and type `1234`.
   Expected: the box reads `1234`.

3. Click **Set**.
   Expected: no error message, and **Current** shows a number close to `1234`.

4. Go to the game and look at the number.
   Expected: it reads `1234`.

5. Return to HexForge, click the **Value** box, clear it, and type `12x4`.
   Expected: the box shows `12x4`.

6. Click **Set**.
   Expected: an error message appears saying the value is not a number, and the
   **Current** column does not change.

7. Go to the game and look at the number.
   Expected: it still reads `1234`, unchanged by step 6.

8. Return to HexForge, click the **Value** box, clear it, and type `-1`.
   Expected: the box shows `-1`.

9. Click **Set**.
   Expected: either an error appears, or the game's number becomes a very large
     number (this is the game's own limit, not a failure).

10. Go to the game and look at the number.
    Expected: it is either unchanged or a large number, and the game is still
    running.

**PASS if:** step 3 wrote exactly `1234`, and step 6 refused without changing the
number.

**FAIL if:** step 6 writes something, or step 3 writes a different number without
an error.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Step 9 observed: ___
Step 10 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 33: Writing inside a protected page does not crash the game

**Purpose:** Proves the tool can open a protected page and write a byte without
crashing the game, and that reading still works afterwards.

**Prerequisites:**
- HexForge is attached and the game is running.
- Test 23 is done, so you have an address in the game's code.

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Memory Map** tab.
   Expected: a list of memory regions with a **Prot** column containing short
   codes such as **R--**, **RW-** or **R-X**.

2. Look down the **Prot** column for any row whose code contains an **X**, for
   example **R-X** or **RWX**, and write that code here: __________.
   Expected: a three-letter code containing an X.

3. Click the **Hex** tab, click the address box, clear it, and type the code
   address from test 23, step 5.
   Expected: the address box shows your address.

4. Click **Go**.
   Expected: a grid of bytes appears.

5. Click once on the first byte in the grid.
   Expected: a small box appears below the grid saying "editing +0" with the
   address.

6. Look at the number already in the small edit box and write it here:
   __________.
   Expected: two characters, for example `48` or `E8`.

7. Type the **same two characters** into the small edit box.
   Expected: the box shows the same characters you wrote down.

8. Click **Write byte**.
   Expected: a small message says **byte written**, and the grid still shows
     numbers.

9. Go to the game and press the action that uses that code five times.
   Expected: the game keeps running.

10. Return to HexForge and click the up arrow above the byte grid.
    Expected: the grid shows a different area's bytes, and the tool does not error.

**PASS if:** the write reported success, the grid still displayed bytes, and the
game ran afterwards.

**FAIL if:** the tool errors, the grid goes blank, or the game closes.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Step 9 observed: ___
Step 10 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 34: Auto-Track finds a value by playing

**Purpose:** Proves you can find an unknown value using only hotkeys while you play.

**Prerequisites:**
- The game is running, in game, and you can see a number that goes down when you
  use something (ammo, health, or money).
- HexForge is attached.
- The number is **not** known to you; do not type it anywhere.

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Scanner** tab.
   Expected: a **search inside the game module only** tick box (leave it
   **unticked**) and a button **Start Auto-Track (unknown value)** are shown.

2. Click **Start Auto-Track (unknown value)**.
   Expected: the progress bar finishes, a match count appears, the log says
   auto-track was armed, and no "CAPPED" warning is shown. If it says CAPPED,
   write that here and mark this test BLOCKED with "scan cap reached": ________.

3. Write down the match count shown above the results: __________.
   Expected: a large number (millions is normal for unknown scans).

4. Look at the game and write down the number you can see: __________.
   Expected: a whole number visible in the game.

5. Make that number go **down** once (fire one shot, or take damage), then press
   **Ctrl+F5** even with the game in front.
   Expected: the match count goes down.

6. Make the number go **down** again, then press **Ctrl+F5** again.
   Expected: the match count goes down again.

7. Repeat step 6 until fewer than 30 matches remain.
   Expected: a short list of results.

8. Click **Stop Auto-Track**.
   Expected: the log says auto-track was disarmed.

9. Right-click the first result and click **Add to Trainer**.
   Expected: a message says it was added, and the Trainer tab has a new row.

10. Click the **Trainer** tab and look at that row's **Current** column.
    Expected: it shows the same number you last saw in the game.

**PASS if:** the count fell after every Ctrl+F5 and the Trainer row shows the game's number.

**FAIL if:** a hotkey does nothing, the count rises, or the Trainer row shows a
number different from the game.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Step 9 observed: ___
Step 10 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 35: Make Sig produces a unique, restart-proof signature

**Purpose:** Proves the tool builds a signature that hides the memory addresses
inside it, so it survives the game being rebuilt.

**Prerequisites:**
- HexForge is attached to your game, and you can fire the weapon once.
- You have a value address to watch: do test 27 steps 1-2 to find your ammo
  number, then right-click the result and click **Copy address**.
- **Find Writes is opt-in and can close your game.** The tab shows a warning and
  asks you to tick a box before Start watching works. Read it. Only use this on a
  game you can restart.

**Expected duration:** 12 minutes

**Steps:**

1. Click the **Find Writes** tab, paste your address into the address box, tick
   the risk box, and click **Start watching**.
   Expected: the hits table has at least one row.

2. Look at the buttons on the first hit row.
   Expected: there is a **Make Sig** button next to **Make AOB**.

3. Click **Make Sig**.
   Expected: the log shows a line that starts "signature (unique" and the
   Scanner tab's pattern box is filled with bytes containing **??**.

4. Look at the pattern in the Scanner tab's pattern box.
   Expected: it contains **??** in at least one place, not only plain hex bytes.

5. Write the pattern here: __________.
   Expected: groups of two hex characters and question marks.

6. Click the **Scanner** tab, make sure **AOB pattern** is selected, and click
   **Scan AOB**.
   Expected: exactly **1** match.

7. Read the match count.
   Expected: the number is exactly 1.

**PASS if:** the log says the signature is unique and the scan finds exactly 1 match.

**FAIL if:** the signature has no **??**, the log says it is not unique, or the
scan finds 0 or more than 1.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 36: Stick? tells you whether a freeze will work

**Purpose:** Proves the tool checks whether the game overwrites a value, so you
are told to use a code patch when freezing would not work.

**Prerequisites:**
- Test 29b is done, so a working value cheat row exists (or any value row).
- HexForge is attached and the game is running.

**Expected duration:** 8 minutes

**Steps:**

1. Click the **Trainer** tab and find a value row (not a script or NOP row).
   Expected: the row has a **Set** button and a **Stick?** button.

2. Click the **Value** box and type a number clearly different from the game's
   current number (for example add 50).
   Expected: the box shows your new number.

3. Click **Stick?**.
   Expected: the log shows a line starting "stick test for" followed by
   **sticks** or **reverted by the game**.

4. Write which one it said here: __________.
   Expected: one of those two words.

5. Go to the game and look at the number.
   - If the log said **sticks**, the number should be your typed number.
   - If the log said **reverted by the game**, the number should be back to what
     it was before.
   Expected: the game matches the log's verdict.

6. Return to HexForge and look at the log line under the stick test.
   Expected: if it reverted, the next line says to use Find Writes and a code
     patch instead.

**PASS if:** the game's number matches the log's verdict in step 5.

**FAIL if:** the log says sticks but the game shows a different number, or the
game shows your number while the log says reverted.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 37: Diagnose recipe reports a broken signature

**Purpose:** Proves the tool tells you which saved cheat stopped working after a
change, instead of leaving every cheat silently unresolved.

**Prerequisites:**
- Test 29a is done, so a saved Trainer file exists with at least one AOB NOP or
  pointer cheat. If you only have value cheats, do test 35 first and click
  **+NOP cheat** to create one.
- HexForge is attached and the game is running.

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Trainer** tab.
   Expected: your saved cheats are listed, and a **Diagnose recipe** button is
   shown.

2. Click **Diagnose recipe**.
   Expected: the log shows "recipe diagnosis:" followed by how many cheats are
   healthy.

3. Write that summary line here: __________.
   Expected: a line like "3/4 cheats healthy".

4. Find an **AOB** cheat row (a NOP cheat), click its **i** button, and read the
   pattern in the popup.
   Expected: a hex pattern is shown.

5. Change one pair of hex characters in that pattern to **ZZ** so it is no longer
   valid hex, then close the popup.
   Expected: the popup closes.

6. Click **Diagnose recipe** again.
   Expected: the log now lists that cheat with "invalid cheat configuration".

7. Put the original characters back, then click **Diagnose recipe** once more.
   Expected: the summary returns to the same number of healthy cheats as step 3.

**PASS if:** step 6 names the broken cheat and step 7 restores the healthy count.

**FAIL if:** step 6 reports no problem, or step 7 does not recover.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 38: Replace a game instruction with your own code

**Purpose:** Proves you can replace the instruction that runs when you fire with
your own code, the real trainer-style cheat, and undo it.

**Prerequisites:**
- The game is running, in game, you can fire, and HexForge is attached.
- You have done test 23 steps 1-10, so you have the address of the instruction
  that changes your ammo, and you wrote down its text (for example
  `mov [rcx+0x20], eax`).
- Write the instruction text here: __________.

**Expected duration:** 12 minutes

**Steps:**

1. Click the **Disasm** tab and, in the **Replace instruction with code** box,
   click **use current address**.
   Expected: the address box under it fills with an address.

2. In the large code box, type a line that writes a large value the way the game
   does, for example if the instruction was `mov [rcx+0x20], eax` type:

   ```
   mov dword ptr [rcx+0x20], 999
   ```

   Expected: the text is in the box.

3. Leave **Advanced (unsafe)** **unticked**.
   Expected: the box is clear.

4. Click **Apply replacement**.
   Expected: a message says the replacement was applied, and the **Patches** list
   gains one entry.

5. Go to the game and fire several shots.
   Expected: the number no longer drops below 999 while the replacement is on
   (or stays at 999).

6. Return to HexForge and click **revert** on that Patches entry.
   Expected: the entry disappears.

7. Go to the game and fire one shot.
   Expected: the number goes down normally again.

**PASS if:** firing stopped lowering the value while applied, and lowering worked
again after revert.

**FAIL if:** the replacement is refused with an error you did not expect, the game
closes, or the value does not return to normal after revert.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 39: A big Auto Asm script does not freeze the window

**Purpose:** Proves Check/Enable run the module scan on a background worker, with a
progress bar and a Cancel button, instead of freezing the UI.

**Prerequisites:**
- HexForge is attached to the game (a large game is best).
- You have a real instruction address (test 23 step 9).

**Expected duration:** 8 minutes

**Steps:**

1. Click the **Auto Asm** tab, click **Clear**, and paste this, replacing `ADDRESS`
   with your instruction address and `MODULE` with the game's module name (for
   example `re3.exe`):

   ```
   [ENABLE]
   aobscanmodule(scan, MODULE, 89 41 20)
   alloc(newmem, 64, scan)
   [DISABLE]
   ```

   Expected: the text is in the box.

2. Click **Check (no writes)**.
   Expected: a progress bar appears under the buttons, the window still responds
   (you can move it and click tabs), and finally a status line appears.

3. If the status says "check passed", note it here: __________.
   Expected: either "check passed" or a clear error naming a line; the window never
   became unresponsive.

4. Type a second identical script and click **Check** again, then immediately click
   **Cancel** while the bar is moving.
   Expected: within a second the status shows "scan cancelled" (or the check ends),
   and the window stayed responsive.

5. Now replace the first script line with a whole-process scan, replacing
   `PATTERN` with the bytes from test 35 (your Make Sig pattern):

   ```
   [ENABLE]
   aobscan(scan, PATTERN)
   alloc(newmem, 64, scan)
   [DISABLE]
   ```

   Expected: the text is in the box.

6. Click **Check (no writes)**.
   Expected: the scan runs (it reads more memory than a module scan) and ends with
   either "check passed" or a clear error; the words **unsupported directive** do
   **not** appear.

**PASS if:** the window never froze, Cancel stopped the work, and `aobscan` was
accepted (not reported as unsupported).

**FAIL if:** the window stops responding, Cancel does nothing, or `aobscan` is
rejected as an unsupported directive.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 40: Import a Cheat Engine .CT table

**Purpose:** Proves value cheats can be imported from a Cheat Engine table, and
that entries HexForge cannot represent are reported, not silently dropped.

**Prerequisites:**
- HexForge is open (a game does not need to be attached for the parse to run).
- A small .CT file. If you have none, make one: open Notepad, paste the text
  below, and save it as `demo.CT`.

  ```
  <?xml version="1.0" encoding="utf-8"?>
  <CheatTable>
   <CheatEntries>
    <CheatEntry>
     <Description>"Ammo"</Description>
     <VariableType>4 Bytes</VariableType>
     <Address>00A1B2C3</Address>
    </CheatEntry>
   </CheatEntries>
  </CheatTable>
  ```

**Expected duration:** 6 minutes

**Steps:**

1. Click the **Trainer** tab and click **Import .CT**.
   Expected: a file picker opens.

2. Choose your `demo.CT` and click **Open**.
   Expected: a status line says "CT import: 1 added", and a new Trainer row named
   **Ammo** appears.

3. Look at the **Type** column of the new row.
   Expected: it reads **int32**.

4. Open `demo.CT` in Notepad and add a second entry with
   `<VariableType>Auto Assembler Script</VariableType>`, save, and import it again.
   Expected: the status says "1 skipped (see Log)", and the Log shows a line naming
   the script entry as not imported.

**PASS if:** the value entry imported with the right type, and the script entry was
reported as skipped.

**FAIL if:** nothing imports, the wrong type is shown, or the skipped entry is
silently dropped with no log line.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 41: Lua REPL with history and error line

**Purpose:** Proves the one-line Lua prompt evaluates code, keeps history, and
reports which line failed.

**Prerequisites:**
- HexForge is attached to the game and the runtime is injected and connected
  (Targets tab: the game shows **[runtime]**, then Runtime tab **Connect to
  runtime**).

**Expected duration:** 8 minutes

**Steps:**

1. Click the **Runtime** tab and scroll to the **REPL** box.
   Expected: a transcript area and a one-line prompt are shown.

2. Click the prompt, type `umf.log("hello")`, and press **Enter**.
   Expected: the transcript shows `> umf.log("hello")` and a response, and the
   runtime log shows `hello`.

3. Press the **Up arrow**.
   Expected: the prompt fills with `umf.log("hello")` again.

4. Clear the prompt, type `local x = 1` then Enter, then type `error("boom")` and
   Enter.
   Expected: the transcript shows an error containing `boom`, and the highlighted
   preview marks the failing line in red and prints "last error was on line N".

**PASS if:** the prompt evaluates, Up recalls history, and the error line is shown.

**FAIL if:** the prompt does nothing, Up does not recall, or no line is reported.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 42: Trainer window layout reaches the exported .exe

**Purpose:** Proves a layout set here — columns, button size, order, hidden rows — is
saved into the trainer and shown by the exported program.

**Prerequisites:**
- Test 25b is done, so you can export a Trainer .exe.
- At least two cheats in the Trainer.

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Trainer** tab and open **Trainer window layout**.
   Expected: sliders for columns, width, height and spacing, and a list of cheats.

2. Drag **columns** to **2**.
   Expected: the slider reads 2 and the line under the list says "layout valid".

3. In the cheat list, click **hidden** next to the second cheat, then click **up**
   next to the third cheat.
   Expected: the second cheat shows hidden, and the order of the list changes.

4. Click **Save**, then **Export Trainer (.exe)** and save to your Desktop.
   Expected: a message shows the saved path.

5. Close HexForge, then double-click the exported .exe.
   Expected: the trainer opens, and its cheat list shows the cheats in your new
   order, with the hidden one missing.

**PASS if:** the exported program reflects the order and hidden setting you chose.

**FAIL if:** the exported program ignores the layout, or Save/Export reports an error.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 43: Build an infinite-ammo raw detour trainer that survives a restart

**Purpose:** Proves the unproven "raw detour" path: inject your own code at the
instruction that changes ammo, save it as a trainer cheat, export a standalone
.exe, and have it re-find and re-apply after a game restart.

**Prerequisites:**
- The game is running, in game, and you can fire a weapon.
- HexForge is attached to the game.
- You have the code pattern for the ammo-decrement instruction and the register it
  uses. If you do not, do test 35 first: **Make Sig** on the Find Writes hit gives
  you a restart-proof pattern. The instruction text you need is shown in Disasm
  (for example `mov [rcx+0x20], eax`, or `sub [rcx+0x14], eax`).
- Write the pattern here: __________
- Write the instruction text here: __________

**Expected duration:** 20 minutes

**Steps:**

1. Click the **Trainer** tab and click **Add raw detour**.
   Expected: a new row appears labelled **raw detour** with **raw (unacknowledged)**
   in its address column, and the log tells you to fill it in.

2. Click the **i** button on that row.
   Expected: a red banner reading "Unproven / author's responsibility", plus fields
   for a location pattern, a module, a code box, and the acknowledgement checkbox.

3. Type your pattern into the **location pattern** box.
   Expected: the box holds the hex bytes and `??` wildcards.

4. Type the game's module name (for example `re3.exe`) into the **module** box, or
   leave it empty to scan the whole process.
   Expected: the box holds the module name or is empty.

5. In the code box, type a line that writes a large value the way the game does,
   for example if the instruction was `mov [rcx+0x20], eax` type:

   ```
   mov dword ptr [rcx+0x20], 999
   ```

   Expected: the text is in the code box.

6. Leave the acknowledgement box **unticked**, close the popup, and tick the
   row's **Freeze** box in the main list.
   Expected: the row un-ticks itself and the log says the acknowledgement is
   required. The cheat does NOT turn on.

7. Open the **i** popup again, tick **"I understand this injects custom logic and
   cannot be certified"**, and close it.
   Expected: the checkbox stays ticked and the row now reads **raw detour**
   (acknowledged).

8. Tick the row's **Freeze** box.
   Expected: the row shows **ON**.

9. Go to the game and fire several shots.
   Expected: the ammo no longer drops below 999 (or stays at 999).

10. Return to HexForge, untick **Freeze**, and fire once.
    Expected: ammo drops by one again; the row shows off.

11. Tick **Freeze** again, click **Save**, then **Export Trainer (.exe)** and save
    to your Desktop.
    Expected: a message shows the saved .exe path.

12. Close HexForge completely, then close the game completely and reopen it, and
    load your save so you are in game again.
    Expected: the game runs normally with normal ammo behaviour.

13. Double-click the exported .exe on your Desktop.
    Expected: the trainer window opens with your raw detour row.

14. In the trainer window, attach to the game if it asks, then tick the row's
    **freeze** box.
    Expected: the box ticks and the row shows **ON**.

15. Go to the game and fire several shots.
    Expected: ammo no longer drops below 999.

**PASS if:** the detour applied in HexForge (step 9), reverted cleanly (step 10),
and after a full restart the exported trainer re-found the site and applied it
(step 15).

**FAIL if:** the detour refuses with a pattern error you did not expect, the game
closes, or the exported trainer cannot attach or apply after restart.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Step 8 observed: ___
Step 9 observed: ___
Step 10 observed: ___
Step 11 observed: ___
Step 12 observed: ___
Step 13 observed: ___
Step 14 observed: ___
Step 15 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 44: A Lua scan runs in the background and can be scoped

**What it proves:** a Lua value scan no longer blocks the window or times out, and
a scoped scan is much faster than a whole-process scan.

**Prerequisites:**
- HexForge is attached to the game and the runtime is connected.
- The game is in game with a visible ammo count. Note the number: __________

**Expected duration:** 10 minutes

**Steps:**

1. Open the **Runtime** tab. In the Lua editor, replace the text with:

   ```lua
   h = umf.scan(2, <ammo number>, "writable")
   if h then
     umf.log("candidates: " .. umf.scan_count(h))
     for i = 0, math.min(umf.scan_count(h), 8) - 1 do
       umf.log(string.format("[%d] 0x%X = %d", i,
                umf.scan_addr(h, i), umf.scan_value(h, i)))
     end
   else
     umf.log("scan refused")
   end
   ```

2. Click **Run Lua**.
   Expected: the button greys out and a "running for N.Ns" line appears. The
   window still responds: you can switch tabs and the game keeps running.

3. Wait for the run to end.
   Expected: the Response box reads `ok`, the log stream shows
   `[lua] candidates: ...`, and no `rpc timeout` appears.

4. Drag the small divider just below the **Runtime log stream** box up or down.
   Expected: the box grows or shrinks with the drag.

5. Click **Copy Log**, then paste into Notepad.
   Expected: the log lines are on the clipboard. **Open in Notepad** opens the
   same text.

6. Run a scoped code scan (module only) in the REPL:

   ```lua
   local hit = umf.aob("48 89 5C 24 08")   -- replace with a real pattern
   local hs = umf.scan(2, 1, "re3.exe")
   umf.log("module scan: " .. tostring(hs))
   ```

   Expected: both return quickly (a module scan visits only the image, not the
   whole heap).

7. Try an unloaded module:
   `local h,e = umf.scan(2, 1, "not_a_module.dll")`
   Expected: `h` is `nil` and `e` names the module problem; it does not fall back
   to a whole-process scan.

**PASS if:** step 2 never freezes the window, step 3 never times out, the log box
resizes (step 4), and the scoped scan is clearly faster than the whole-process
scan.

**FAIL if:** the app stops responding, the Response box says `rpc timeout`, the
log box cannot be resized, or an unloaded module silently scans everything.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Step 7 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 45: Auto-run a saved Lua script and freeze through a pointer chain

**What it proves:** a saved script runs on every connect, and `umf.read_ptr_chain`
resolves a multi-level pointer safely so a value can be frozen without NOPing code.

**Prerequisites:** HexForge attached and connected; you have a working script (for
example the ammo floor-freeze using `umf.scan(2, n, "writable")`).

**Expected duration:** 12 minutes

**Steps:**

1. Save your script as `ammo.lua` somewhere outside the game folder.
2. Runtime tab, under "Run a saved script when the runtime connects": **Browse**
   to `ammo.lua`, tick **Run on connect**. Restart HexForge.
   Expected: the path and tick are still there after the restart (saved in
   `hexforge.ini`).
3. Reconnect to the runtime.
   Expected: the log says `auto-run: executing ...` and the script's own logs
   appear, with no paste needed.
4. In the REPL, test pointer math against a real chain you know (or a two-hop
   static you can read):
   ```lua
   local a = umf.read_ptr(0xBASE + 0x10)   -- first hop
   local b = umf.read_ptr_chain(0xBASE, 0x10, 0x20)
   umf.log(string.format("a=%s b=%s", tostring(a), tostring(b)))
   ```
   Expected: both print addresses; `read_ptr_chain` returns nil if any link is
   null instead of crashing.
5. Freeze through the chain:
   ```lua
   local addr = umf.read_ptr_chain(0xBASE, 0x10, 0x20)
   if addr then umf.on_frame(function()
     if umf.read_i32(addr) < 30 then umf.write_i32(addr, 30) end
   end) end
   ```
   Expected: the value stays at 30 with no code patch installed.

**PASS if:** the script auto-runs on connect after a restart, and the pointer chain
resolves (or cleanly returns nil on a broken link) without stopping the worker.

**FAIL if:** the script does not run on connect, the path is not remembered, or a
bad chain crashes/errors the Lua worker.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 46: Toggle a Lua cheat from the Trainer and in-game overlay

**What it proves:** a working Lua script becomes a saved Trainer row you can switch
on/off from the Trainer list and from the in-game overlay, not only on injection.

**Prerequisites:** injected runtime connected; a working Lua enable script (for
example the ammo floor freeze using `umf.scan`/`on_frame`).

**Expected duration:** 10 minutes

**Steps:**

1. Trainer tab, click **Add Lua cheat**.
   Expected: a new row labelled "Lua cheat", Type column "lua", Current "off".

2. Open the row's **i** popup. Paste your ENABLE chunk, and a DISABLE chunk that
   undoes it (e.g. `umf.off_frame(id)`). Close the popup.
3. Tick the row's **Freeze** box.
   Expected: Current shows "running" then "ON"; the script's effect applies in-game.
4. Open the in-game overlay (Show in-game overlay if needed) and toggle the same row.
   Expected: the row's Current flips ON/off and the effect follows.
5. Click **Save** and reload the trainer file (Load).
   Expected: the Lua row reloads DISARMED (Current "off") and does not run a script
   on load; ticking Freeze re-arms it.
6. (Optional) Export Trainer (.exe) and open it.
   Expected: the Lua row shows "Studio only" and its toggle is disabled.

**PASS if:** the cheat toggles from the Trainer and the overlay, loads disarmed, and
never runs automatically just because the file was opened.

**FAIL if:** the script runs on load, the overlay toggle does nothing, or the game
is disturbed when the row is saved/reloaded.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Step 6 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 47: Restore a NOP from Lua; CT tree editing; hook inspector

**What it proves:** a Lua NOP can be undone without re-finding the (now patched)
pattern, imported `.CT` entries can be organised into folders, and hook arguments
are visible live.

**Prerequisites:** injected runtime connected to the game.

**Expected duration:** 12 minutes

**Steps:**

1. In the REPL, run this against a real instruction you are willing to NOP for a
   moment:
   ```lua
   local a = umf.aob("89 41 20 48 8B 7C 24 40", "re3.exe")
   nop_addr, nop_orig = a, select(2, umf.nop(a, 3))
   umf.log(string.format("nop at %X, saved %d bytes", a, #nop_orig))
   ```
   Expected: the log shows the address and 3 saved bytes.
2. Confirm the effect, then restore with the saved bytes:
   `umf.restore(nop_addr, nop_orig)`
   Expected: the original behaviour returns. Run `umf.nop(nop_addr, 3)` again, then
   `umf.restore(nop_addr)` (no bytes) — also restores via the undo ring.
3. Trainer tab: **Import .CT** a table, then open **CT tree editor** and click
   **Build tree from last .CT import**.
   Expected: a folder "Imported" holds the entries.
4. Add a subfolder, right-click entries to **Move into** it, **Move up/down**,
   **Rename**, and **Delete** a folder.
   Expected: the tree updates; deleting a folder removes its children; the Trainer
   cheat list is unchanged until you use "Add to Trainer".
5. Install a hook in the REPL (`umf.hook(umf.resolve("dll!fn"), function(rcx,rdx,r8,r9) ... end)`),
   trigger the call in-game, then open Runtime -> **Hook inspector**.
   Expected: the row's hits increase and the four argument columns and result show
   the last call.

**PASS if:** the NOP restores without re-finding the pattern, the tree edits apply
and never alter live cheats, and the inspector shows live arguments.

**FAIL if:** restore does nothing, tree edits corrupt the Trainer list, or the
inspector never updates.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 48: Hooking a mid-function instruction does not crash; speedhack

**What it proves:** a default (detour) hook on a mid-function instruction runs the
callback and lets the game continue, instead of crashing as a replace hook did; the
Disasm box accepts module+offset; and the Expert-gated speedhack scales and restores.

**Prerequisites:** injected runtime connected; Expert mode ON (Settings).

**Expected duration:** 12 minutes

**Steps:**

1. Open Disasm, type `re3.exe+CD41E1` (a real mid-function instruction), press
   Disassemble.
   Expected: it disassembles at that address (does not clear to 0).
2. Right-click a mid-function instruction -> **Copy address**; paste it into the
   Runtime tab **Quick hook** box with **force return** UNCHECKED, click Install.
   Expected: log reports a detour hook; play the game and fire, walk, etc.
   The game keeps running (no crash).
3. Runtime -> Hook inspector: confirm hits increase and rcx/rdx (and xmm if a float
   call) are shown.
4. In Settings, move the Speedhack slider to 2.00x, click **Apply speed**, then
   move around in-game.
   Expected: the game runs faster; no crash. Click **Reset clock**; speed returns
   to normal.
5. (Optional) Try force return on a mid-function instruction with Expert mode: it is
   allowed because Quick hook sets allow_any, but note it can crash a mid-function
   site - prefer detour. Close/reopen the game if needed.

**PASS if:** the mid-function detour does not crash, Disasm parses module+offset,
the inspector shows hits/args, and speed changes and restores.

**FAIL if:** hooking a mid-function instruction crashes, Disasm clears to 0, or the
clock does not restore with Reset clock.

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# TEST 49: Detour hook on a 3-byte setter keeps the original RAX (no crash)

**What it proves:** a default detour hook on the exact site that crashed
(`mov [rcx+0x20], eax`, 3 bytes) runs the callback, then replays the stolen
instruction with RAX/RCX/RDX/R8/R9/RFLAGS and XMM intact, so the game keeps running.

**Prerequisites:** injected runtime (the freshly rebuilt umf_runtime.dll); Expert
mode not required for detour mode.

**Expected duration:** 10 minutes

**Steps:**

1. Rebuild/reinject, launch the game, attach, connect the runtime.
2. Runtime tab -> Quick hook: paste `re3.exe+<offset of the 3-byte mov [rcx+0x20],eax>`
   (or the absolute address), leave **force return** UNCHECKED, click Install.
   Expected: log says `detour hook at ...`; no error.
3. Play: fire a bullet, walk, take damage.
   Expected: the game keeps running (no crash), and the value that instruction
   writes still updates normally (the original ran).
4. Hook inspector: the row's hits increase and rcx/rdx show the game's values.
5. In-game, confirm ammo/health/etc. behave normally (the detour did not change
   behaviour, it only observed).

**PASS if:** the game does not crash and the hooked instruction still does its job.

**FAIL if:** the game crashes on the first call, or the value stops updating
(original not replayed).

**Record your result here:**
```
Step 1 observed: ___
Step 2 observed: ___
Step 3 observed: ___
Step 4 observed: ___
Step 5 observed: ___
Overall: PASS / FAIL / BLOCKED
Screenshot or log path (if any): ___
Notes: ___
```

---

# Final sign-off

```
Your name:                        ___________
Date:                             ___________
Game used (name and version):     ___________
Windows version:                  ___________
Tests PASSED:                     ___________
Tests FAILED:                     ___________
Tests BLOCKED:                    ___________
Anything strange you noticed:     ___________
```
