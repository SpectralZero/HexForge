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
BLOCKED. Running all 23 takes about **4 hours 25 minutes of test time**, and
about **5 hours 15 minutes** once you add starting the game and moving between
tests. That is one long afternoon, or four short sessions — see the plan below.

**Suggested session plan** (do them in this order, and you can stop between any
two):

| Session | Tests | Test time | With setup |
|---|---|---|---|
| 1. Setup and light checks | 19.18, 22.4, 30.7, 31, 33 | 37 min | ~50 min |
| 2. Finding and keeping values | 27, 26, 28, 29a | 65 min | ~70 min |
| 3. Code patching | 23, 24a, 24b, 25a, 25b, 19.12, 30-safety | 89 min | ~1 h 40 min |
| 4. Restart and write values | 29b, 29c, 32 | 33 min | ~45 min |
| 5. Automation | 34, 35, 36, 37 | 38 min | ~55 min |

Test time adds up to 262 minutes (4 h 22 min); the extra is starting the game and
moving between tabs. If a session runs long, stop at a test boundary. Never stop
in the middle of a test.

---

## Summary table

| Test | What it proves | Minutes | Runs after |
|---|---|---|---|
| 19.12 | Two code patches on the same site: the second is refused | 10 | practice |
| 19.18 | A 32-bit game is spotted and the assembler is switched off for it | 5 | none |
| 21.2 | A Lua code cave keeps the game running while you shoot | 20 | BLOCKED (see blockers) |
| 21.7 | The Lua undo line puts the game back to normal | 10 | BLOCKED (see blockers) |
| 22.4 | Switching from Modules to Disasm and Hex works in both directions | 6 | none |
| 23 | A code detour runs and can be switched off | 12 | practice |
| 24a | Check writes nothing; only Enable changes the target | 10 | practice |
| 24b | A cave body that would change flags is refused | 8 | practice |
| 25a | A cave script works as a Trainer cheat with a tick box | 10 | practice |
| 25b | A cave script Trainer cheat works as a standalone .exe | 12 | 25a |
| 26 | A pointer path survives a game restart | 25 | none |
| 27 | A big scan pages through results and narrows down | 15 | none |
| 28 | The struct viewer lists fields, follows a pointer, and writes a C++ file | 15 | none |
| 29a | A pointer cheat can be saved to a Trainer file | 10 | 26 |
| 29b | A saved pointer cheat works again after a game restart | 15 | 29a |
| 29c | A pointer cheat can be switched on and off with a function key | 8 | 29b |
| 30.7 | Moving between Scanner, Disasm and Hex keeps the address you picked | 8 | none |
| 30-safety | The tool refuses to change targets while a patch is on | 8 | practice |
| 31 | A bad patch script is refused and the game is not touched | 8 | none |
| 32 | Typing an exact number writes exactly that number | 10 | 29b |
| 33 | Opening and writing inside a protected page does not crash the game | 10 | none |
| 34 | Auto-Track finds a value with hotkeys while you play | 10 | none |
| 35 | Make Sig builds a unique wildcard signature | 10 | none |
| 36 | Stick? tells you whether a freeze will work | 8 | 29b |
| 37 | Diagnose recipe reports a broken saved cheat | 10 | 29a or 35 |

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
- **Code tests use the practice target, not your game.** 19.12, 23, 24a, 24b,
  25a, 25b and 30-safety run against `hexforge_patch_fixture.exe`, which you
  start by double-clicking it. If that program will not start, mark those tests
  BLOCKED with "practice target did not start". Do not run them against your game.
- **Any test needs an offline game you are allowed to modify.** If you do not have
  one, mark every game test BLOCKED and run only 19.18 plus the practice-target tests.

---

## How to read the two counters you will use most

- **Current** (Trainer tab): the number the game has right now.
- **Value** (Trainer tab): the number the tool will write when you switch the
  cheat on.

If Current and Value are the same, the cheat is doing nothing yet. That is normal
before you tick Freeze.

## Practice target for the code tests

Tests 19.12, 23, 24a, 24b, 25a, 25b and 30-safety change **code**. HexForge only
allows a code patch on one exact shape of function: a tiny function that is just
`mov eax, <number>` then `ret`. Real games almost never contain that shape, so
these tests use a **practice target** instead of your game. It is a small program
that ships next to HexForge and is safe to break.

1. Open the folder where HexForge is installed (the folder with
   `hexforge_tool.exe`).
2. Double-click **hexforge_patch_fixture.exe**.
   Expected: a black window opens and prints:

   ```
   HexForge practice target
   PID             : <a number>
   code site (hex) : <a hexadecimal address>
   ...
   site() returns 1  (original)
   ```

3. Write both numbers down here, because the code tests use them:
   PID: __________  code site: __________
4. Leave that black window open. It shows what the practice function returns.

If you close it, or a test kills it, just double-click it again and note the new
numbers. It is disposable.

---

# TEST 19.12: Two code patches on the same site are refused

**Purpose:** Proves the tool refuses to put a second code patch on a site that
already has one.

**Prerequisites:**
- The practice target is running and you noted its PID and code site.
- HexForge is attached to the practice target (see the checklist).

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Auto Asm** tab. Click the **script name** box and type
   `firstpatch`.
   Expected: the name box reads `firstpatch`.

2. Click the big script box and type this, replacing `SITE` with your code site:

   ```
   [ENABLE]
   alloc(newmem,16,SITE)
   newmem:
   mov eax, 7
   jmp returnhere
   SITE:
   jmp newmem
   returnhere:
   [DISABLE]
   ```

   Expected: the text is exactly in the box.

3. Click **Check (no writes)**.
   Expected: the status says **check passed**.

4. Click **Enable (apply)**.
   Expected: the status says **enabled: firstpatch**.

5. Look at the black practice window.
   Expected: it prints `site() returns 7  <- changed by HexForge`.

6. Click **Clear**, set the name box to `secondpatch`, and type the same script
   but with `mov eax, 9` instead of `mov eax, 7`.
   Expected: the name reads `secondpatch` and the body says `mov eax, 9`.

7. Click **Enable (apply)**.
   Expected: a red error appears that includes **already patched** and the name
   **firstpatch**.

8. Look at the black practice window.
   Expected: it still prints `site() returns 7`; the first patch is untouched.

9. In the enabled list at the bottom of Auto Asm, click **Disable** on
   `firstpatch`.
   Expected: the enabled list is empty.

10. Look at the black practice window.
    Expected: it prints `site() returns 1  (original)`.

**PASS if:** step 7 was refused and named `firstpatch`, and step 10 shows 1 again.

**FAIL if:** the second patch is accepted, the error does not name `firstpatch`,
or the value does not return to 1.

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

# TEST 23: A code detour runs and can be switched off

**Purpose:** Proves a code cave and jump are installed on a real function, the
target keeps running, and Disable restores it.

**Prerequisites:**
- The practice target is running and you noted its code site.
- HexForge is attached to the practice target (see the checklist).

**Expected duration:** 12 minutes

**Steps:**

1. Click the **Auto Asm** tab, click the **script name** box, and type
   `detourtest`.
   Expected: the name box reads `detourtest`.

2. Click the big script box and type this, replacing `SITE` with your code site:

   ```
   [ENABLE]
   alloc(newmem,16,SITE)
   newmem:
   mov eax, 7
   jmp returnhere
   SITE:
   jmp newmem
   returnhere:
   [DISABLE]
   ```

   Expected: the text is exactly in the box.

3. Click **Check (no writes)**.
   Expected: the status says **check passed**.

4. Click **Enable (apply)**.
   Expected: the status says **enabled: detourtest**.

5. Look at the black practice window.
   Expected: it prints `site() returns 7  <- changed by HexForge`.

6. Wait about two seconds and look again.
   Expected: it keeps printing `site() returns 7`; the practice target is still
   running and does not close.

7. In the enabled list at the bottom, click **Disable** on `detourtest`.
   Expected: the enabled list is empty and the status says it was disabled.

8. Look at the black practice window.
   Expected: it prints `site() returns 1  (original)`.

**PASS if:** the value showed 7 while enabled, the target kept running, and it
returned to 1 after Disable.

**FAIL if:** the value never changes, the practice target closes, or it does not
return to 1.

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

# TEST 24a: Check writes nothing; only Enable changes the target

**Purpose:** Proves the dry run (Check) validates the script without changing the
practice target, and that Enable is what actually applies it.

**Prerequisites:**
- The practice target is running and you noted its code site.
- HexForge is attached to the practice target.

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Auto Asm** tab and type the same `detourtest` script from test 23
   into the big box (or leave it there if you just finished test 23).
   Expected: the box holds a script with `alloc` and `jmp`.

2. Look at the black practice window before checking.
   Expected: it prints `site() returns 1  (original)`.

3. Click **Check (no writes)**.
   Expected: the status says **check passed**.

4. Look at the black practice window again.
   Expected: it still prints `site() returns 1`; Check changed nothing.

5. Click **Enable (apply)**.
   Expected: the status says **enabled:**.

6. Look at the black practice window.
   Expected: it now prints `site() returns 7`.

7. Click **Disable** on the script row.
   Expected: the enabled list is empty.

8. Look at the black practice window.
   Expected: it prints `site() returns 1` again.

**PASS if:** the value stayed 1 after Check, became 7 after Enable, and returned
to 1 after Disable.

**FAIL if:** Check changes the value, or Enable/Disable do not change it.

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

# TEST 24b: A cave body that would change flags is refused

**Purpose:** Proves the tool refuses a code cave that could change the flags of
code running at the same time.

**Prerequisites:**
- The practice target is running and you noted its code site.
- HexForge is attached to the practice target.

**Expected duration:** 8 minutes

**Steps:**

1. Click the **Auto Asm** tab and click **Clear**.
   Expected: the script box is empty.

2. Type this, replacing `SITE` with your code site:

   ```
   [ENABLE]
   alloc(newmem,16,SITE)
   newmem:
   add eax, 1
   jmp returnhere
   SITE:
   jmp newmem
   returnhere:
   [DISABLE]
   ```

   Expected: the text is exactly in the box.

3. Click **Check (no writes)**.
   Expected: a red error appears and includes the words **leaf body**.

4. Click **Enable (apply)**.
   Expected: the same red error appears and the status does not say enabled.

5. Look at the black practice window.
   Expected: it still prints `site() returns 1`; nothing was patched.

**PASS if:** steps 3 and 4 were refused with the leaf-body message and the value
stayed 1.

**FAIL if:** the script is applied, the value changes, or the practice target
closes.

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

# TEST 25a: A cave script works as a Trainer cheat with a tick box

**Purpose:** Proves a cave script can become a Trainer cheat and be switched on
and off with its tick box.

**Prerequisites:**
- The practice target is running and you noted its code site.
- HexForge is attached to the practice target.

**Expected duration:** 10 minutes

**Steps:**

1. Click the **Auto Asm** tab, set the name box to `cavetest`, and type the
   `detourtest` script from test 23 (`mov eax, 7`) into the big box.
   Expected: the name reads `cavetest` and the script is in the box.

2. Click **Add to Trainer**.
   Expected: a message says the script was added, and `cavetest` appears as a new
   Trainer row.

3. Click the **Trainer** tab.
   Expected: the `cavetest` row has **script** in the **Type** column and **off**
   in the **Current** column.

4. Tick the **Freeze** box on the `cavetest` row.
   Expected: the box is ticked and **Current** changes to **ON**.

5. Look at the black practice window.
   Expected: it prints `site() returns 7`.

6. Untick the **Freeze** box on the `cavetest` row.
   Expected: the box is clear and **Current** changes back to **off**.

7. Look at the black practice window.
   Expected: it prints `site() returns 1` again.

**PASS if:** the row shows ON when ticked and off when unticked, and the practice
value follows.

**FAIL if:** the tick box does nothing, the state sticks at ON, or the practice
target closes.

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

# TEST 25b: A cave script cheat works as a standalone program

**Purpose:** Proves an exported Trainer program starts on its own and applies the
cave cheat.

**Prerequisites:**
- Test 25a is done, so the Trainer has the `cavetest` row.
- The practice target is still running.
- HexForge is attached to the practice target.

**Expected duration:** 12 minutes

**Steps:**

1. Click the **Trainer** tab and click **Save**.
   Expected: a message says the Trainer was saved.

2. Click **Export Trainer (.exe)**.
   Expected: a save dialog appears.

3. Choose your Desktop and click **Save**.
   Expected: a message shows the saved .exe path.

4. Write the full path here: __________.
   Expected: a path ending in `.exe`.

5. Click **All OFF** so nothing is enabled in HexForge.
   Expected: every row shows **off**.

6. Close HexForge.
   Expected: the HexForge window closes; the practice window stays open.

7. Open the folder from step 3 and double-click the exported .exe.
   Expected: a small trainer window opens with a `cavetest` row.

8. In that window, if it asks you to choose a game, choose
   **hexforge_patch_fixture.exe**.
   Expected: the trainer attaches and the `cavetest` row becomes available.

9. Tick the `cavetest` box in the trainer window.
   Expected: the box ticks and the row shows ON.

10. Look at the black practice window.
    Expected: it prints `site() returns 7`.

11. Untick the `cavetest` box.
    Expected: the row shows off and the practice window returns to
    `site() returns 1`.

**PASS if:** the exported program opened, attached, and toggled the cheat.

**FAIL if:** the .exe does not open, has no `cavetest` row, or cannot attach to
the practice target.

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

**Purpose:** Proves the tool will not let you leave a patched target and attach to
a different process, which would leave the patch running with nobody watching.

**Prerequisites:**
- The practice target is running and you noted its code site.
- HexForge is attached to the practice target.
- A second program is running, for example Notepad.

**Expected duration:** 8 minutes

**Steps:**

1. Click the **Auto Asm** tab and **Enable (apply)** the `detourtest` script.
   Expected: the status says **enabled:**.

2. In the process list on the left, click **Notepad** once.
   Expected: Notepad is highlighted in the list.

3. Click **Attach**.
   Expected: an error appears and the words include **disable** and **before
   switching**.

4. Click the **Disasm** tab.
   Expected: the tool is still attached to the practice target (its name is at
   the top), and the patch is still listed.

5. Click the **Auto Asm** tab and click **Disable** on the script.
   Expected: the enabled list is empty.

6. Click Notepad in the process list and click **Attach**.
   Expected: the top of the window now shows Notepad.

7. Click the practice target in the process list and click **Attach**.
   Expected: the top shows the practice target again.

**PASS if:** step 3 is refused while patched and step 6 succeeds after Disable.

**FAIL if:** the tool switches targets while patched, or refuses after Disable.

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
   Expected: a **main module only** tick box (already ticked) and a button
   **Start Auto-Track (unknown value)** are shown.

2. Click **Start Auto-Track (unknown value)**.
   Expected: the progress bar finishes in well under a minute, a match count
   appears, the log says auto-track was armed, and no "CAPPED" warning is shown.

3. Write down the match count shown above the results: __________.
   Expected: a number in the thousands or more.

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
