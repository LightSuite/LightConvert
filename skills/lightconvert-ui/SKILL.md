---
name: lightconvert-ui
description: How the window of LightConvert is painted, and what to check after changing it. Read it before touching src/ui.
---

# LightConvert UI

## How it works

- There are no child windows, except one edit control for text. `App::frame(Ui&)` paints
  everything, every time, from the state. Nothing of the screen is stored.
- A page is a function that puts each control once (`ui.button`, `ui.toggle`, `ui.choice`...).
  That one list (`ui.controls`) gives the picture, the click, the keyboard and the screen
  reader. If you paint something by hand that can be clicked, call `ui.put` too.
- `control_id("save", card.id)` identifies a control between frames. It must be the same in
  each frame, and different for each control. The options of a card share its number with its
  buttons: a field called "start" took the clicks of "Convert again", that also was "start".
- Actions run after the frame, and can change the lists. A lambda keeps numbers (`source_id`,
  `card_id`) and looks for them again. It never keeps a pointer or a reference to a `Card`.
- Work that takes time goes to `queue_` (conversions) or `task` (the rest) and comes back with
  `post`. The thread of the window never reads or writes files.
- `Canvas` draws text with DirectWrite and shapes by itself, on one bitmap. There is no
  clipping: to scroll, paint the content first and what stays on top of it later. `ui.clip`
  only limits the clicks.
- What scrolls sets `ui.area`, so the keyboard can reach what is out of view and `reveal` can
  scroll to it. Long lists put one row more at each end for the arrows.

## Rules

- Distances are 4, 8, 12, 16 or 20, always through `ui.s()`.
- Colors come from `Theme`, or from `blend` of two of them. The accent is the one of Windows.
- One accent button for each group of actions. In a card it is accented only below the mouse.
- No message boxes. Errors go where the result would be, and say what to do.
- Names for screen readers say everything: "Save PNG", not "Save".
- Text over a changing width uses `middle` for file names and an ellipsis for the rest.

## Check after a change

1. `scripts\build.bat`, then the window with one file, with several and with none.
2. Light and dark (menu "..."), and the smallest size of the window.
3. 150 %: `LC_OUT=build\dpi`, `LC_FLAGS=-DLC_DPI=144`, `scripts\build.bat`.
4. Only the keyboard: Tab, arrows, Space, Esc, Ctrl+O, Ctrl+F, Ctrl+V and Del.
5. A long name, a file of an unknown type, a conversion that fails and one that is stopped.
