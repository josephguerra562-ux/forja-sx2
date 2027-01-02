# The common point (670 to 672 in the app)

`pcsx2/ForjaPunto.h` makes a place of the game that every console of a room loads, to go on from there all the same: `Hacer` writes it and
`Cargar` loads it. With it a match begins where the host's game was ("La partida empieza: Desde donde vas").

## What has to be the same

1. The same bytes: whoever made the file loads it too. A saved state doesn't keep what "Parejo" counts on its own, so the console that made it
   and went on without loading it isn't where the others are.
2. "Parejo" on before loading (`ForjaParejo::Empezar`), with what everybody agreed on, the same disc and the same memory card.
3. The game halted, in the CPU's thread, out of the EE's loop.
4. Afterwards the same controllers at the same frames. In the middle of a match, `ForjaParejo::Desde(frame)` too: the fingerprints go on with the
   match's frames instead of starting again at 0.

## How it was measured (on a PC, without the GS)

The whole emulator without a screen: two processes load the same file with "Parejo" on and the same random touches, and each one writes at every frame
the fingerprints of `ForjaParejo` (the PS2's memory, the IOP's, the sound's, the registers, the clocks, the cards). Then the two files are compared.

* From a game with its normal settings (what the host does): saved at frame 900, loaded by two new processes. 4000 frames the same in three games.
* In the middle of a match: one saves at frame 1500, loads it and goes on; the other one is new and only loads it. 4000 frames the same in three games.

What made them separate, and is why these are emptied when a state is loaded with "Parejo" on: the reverb nobody hears (`Reverb.cpp`,
`s_forja_reverb_skipped`) and the pending interrupt of the sound's DMA (`spu2.cpp`, `has_to_call_irq_dma`), which no state keeps.

## Spoiled states (671)

The same bench spoils a good point at random (registers, clocks, every part of the internal structures, the sound, the controllers, the container's
names and sizes, a file cut short), with its sum made again as somebody with bad intentions would, and plays 120 frames. It has to end in a message,
in the game as it was, or in the game stopped by the emulator: never in the emulator gone. About 2200 of them: two ended the emulator (a counter with a
divisor of zero) and four left it waiting for ever (a clock far ahead; twice, drawings of the VU1 that never come). Those are looked at
now before the game runs. One of the four is still there: the PS2's own VIF and GIF waiting for each other, as a game could leave them.

`Hacer` doesn't make a point while drawings of the VU1 wait for their turn (`kAMedias`): a state doesn't have them, and everybody would wait for them.
In 50,000 frames of the three games it never happened at the end of a frame.

It isn't a proof. A state is a whole PS2, with the program it runs: that is why it is only taken from who gave you the code.
