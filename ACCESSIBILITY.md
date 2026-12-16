# Accessibility

HexForge is a native Windows desktop application (Dear ImGui + Direct3D 11) with
a small companion runtime that runs inside a target process. This document
explains how we think about accessibility for the tool and its repository, what
we've done, and how to report a barrier you hit.

Accessibility is a continuing practice, not a one-time fix. We want people using
screen readers, magnification, high-contrast themes, keyboard-only navigation,
and other assistive setups to be able to use and contribute to HexForge — and we
want the documentation (README, CONTRIBUTING, issues) to be readable by everyone.

## Priories

- **Repository and documentation** — we aim for the repository's Markdown to be
  usable by assistive tech: a logical heading hierarchy, real lists, descriptive
  link text, alternative text for images, and table headers. Our target is
  [WCAG 2.2 Level AA](https://www.w3.org/TR/WCAG22) for the docs and the GitHub
  site; that is an aspirational goal, not a verified conformance claim.
- **Desktop tool (ImGui)** — the graphical studio is not a browser UI, so the
  web standards above do not map one-to-one. Our current commitments are:
  - Keyboard reachability of the primary workflows where the framework allows it
    (window focus, text inputs, buttons, menus).
  - A resizable, scrollable layout that does not clip controls at small window
    sizes (internal per-tab scrolling, pinned header and tab bar).
  - Readable default sizing (larger log/response boxes) and high-contrast color
    choices, with selectable accent themes.
  - No reliance on color alone for critical state: status is also text
    ("ON"/"off", "undo pending", "Studio only", error text in the Log).
- **Logs and errors** — errors are written as text to the on-disk log
  (`hexforge.log`, `umf.log`) and the in-tool Log tab, not conveyed by color or a
  transient popup alone.

## Known limitations

- The Dear ImGui immediate-mode UI does not expose a full accessibility tree, so
  screen readers (NVDA, JAWS, Narrator) cannot inspect individual widgets the way
  they can with native Win32 controls or HTML. This is a limitation of the UI
  toolkit, not a claim that the tool is fully accessible.
- Tab order and focus indicators follow ImGui's defaults; they are functional but
  not customizable per-widget today.
- Some interactions are inherently pointer-driven (dragging a node in the CT tree,
  dragging the overlay, resizing splitters). Keyboard equivalents exist for the
  core actions (context menus, buttons), but not for every drag gesture yet.
- Embedded screenshots in the README may not all have alternative text while we
  are still producing them; see the images directory under `docs/images/`.

We would rather list these honestly than claim conformance we have not verified.

## Contributor expectations

When you contribute, please help us avoid regressions:

- **Docs / Markdown**: keep a logical heading order (do not skip levels), use real
  list and table syntax, write unique descriptive link text, add meaningful
  `alt` text for images, and give tables header rows.
- **UI changes**: prefer text labels alongside color; keep controls reachable by
  keyboard where the framework allows; do not introduce clipping at normal window
  sizes; test at 100% and 150% display scaling.
- **Errors**: surface failures as text in the Log and on disk, not only as a
  color or a vanishing toast.
- If a change cannot be made accessible for a documented reason (framework
  limitation), note it in the pull request.

## Reporting an accessibility barrier

If something is hard or impossible to use, please tell us — accessibility reports
are expertise, not complaints.

1. **Open an issue** using the bug report template and start the title with
   `[a11y]`.
2. Include, when you can:
   - What you were trying to do and what went wrong.
   - The tab/screen and steps to reproduce.
   - Your display scaling, theme, and any assistive technology you use (with
     versions) — but only if you are comfortable sharing it.
   - A screenshot or recording, if you are comfortable.

You never need to disclose a diagnosis or other personal information.

### Severity

- **Critical** — blocks a core task entirely.
- **Serious** — significant difficulty, but a workaround exists.
- **Moderate** — inconsistent or annoying experience.
- **Minor** — small impact.

### How we respond

- We acknowledge the report respectfully and promptly.
- We explain next steps, known limitations, and any workaround.
- We update the issue when status or timelines change.
- We may ask you to confirm a fix before closing.

## Supported environments

- **OS:** Windows 10 and 11, x64.
- **Rendering:** Direct3D 11. The tool window is a standard Win32 window and
  respects system DPI scaling; the in-game overlay renders inside the target's
  own swapchain.
- **Assistive technology:** not formally verified. The repository/docs are
  intended to be usable with common screen readers; the ImGui tool window has the
  limitations described above.

## Ownership

Accessibility is currently owned by the maintainer,
[SpectralZero](https://github.com/SpectralZero), who triages `[a11y]` reports and
keeps this document current. If ownership changes, it will be updated here.

## Feedback

Suggestions to improve this statement or our practices are welcome via an issue
or pull request. Thank you for helping make HexForge usable by more people.
