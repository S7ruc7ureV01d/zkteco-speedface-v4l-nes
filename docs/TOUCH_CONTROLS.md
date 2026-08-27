# Touch controls: layout, and why there's no combo input

## Layout

The touchscreen is split into zones, all clustered near the bottom of
the screen for one-handed thumb reach:

- Left half: a virtual D-pad, angle-based around its own local
  center - whichever direction (up/down/left/right) a touch point is
  furthest from that center on is the one that wins. This is more
  forgiving than a strict quadrant grid and naturally supports
  diagonals.
- Right half: B (near the D-pad) / A (far side) - matches the
  original NES controller's physical B-then-A left-to-right layout.
- A narrow strip along the top-middle: Select.
- The physical touch-on-glass ring button: Start.

Labels are drawn straight into the final rotated framebuffer (not
into InfoNES's own 256x240 buffer) using the same small hand-rolled
3x5 bitmap font technique as the sibling fbDOOM project, so they stay
a fixed on-screen size/position. Their positions and the actual touch
zone boundaries are derived from the exact same constants
(`TOUCH_TX_MID`, `TOUCH_TY_MID`, etc. in
`src/zkt/InfoNES_System_ZKT.cpp`) specifically so the two can't drift
out of sync with each other.

## No control combos are possible on this hardware

Two things were tried to let two inputs be held at once (e.g. a
D-pad direction + a jump button, for a running jump) - both ruled out
by testing on the real device, not assumed:

1. **Real multitouch.** The touchscreen speaks evdev MT protocol B
   (multiple slots), and the driver code here fully supports tracking
   several simultaneous slots (see `touch_slots[]` in
   `InfoNES_System_ZKT.cpp`). But instrumented with logging, the
   controller was confirmed to never actually report more than one
   active slot at a time in practice, regardless of how many fingers
   were down - the protocol-B framing is there, real simultaneous
   tracking isn't.
2. **Touch + the physical ring button together.** Since the ring
   button is a completely separate evdev key code (not part of the
   touch surface's `ABS_MT_*` axes), the theory was that it could be
   held at the same time as a touch zone even though two touch zones
   can't. Tried directly (reassigning the ring button to A/jump so it
   could combine with a held D-pad direction touch) - didn't work
   either. The ring button turns out to be sensed by the *same*
   underlying touch controller die as the screen itself (already
   established during the fbDOOM port - see that project's README),
   not a separate physical switch, so it shares whatever
   single-point-of-contact limitation the touch surface has.

Net result: this is an apparent hardware limitation of this specific
touch controller, not something fixable in software. Only one input
(one touch zone, or the ring button, but never two at once) can be
active at any moment.
