# Frame capture

Average fps hides spikes. `framecapture` keeps every frame's timings in memory,
then prints a summary and saves a CSV to the game folder once it's done. A
background thread does that, so the end of a capture doesn't stall the game.

```
framecapture              record 30 seconds (or framecapture 120)
framecapture timedemo X   record a whole timedemo
framecapture mark         tag the frames from here on; bind it, and press it when you feel a stutter
framecapture stop         finish early
```

Live captures start once the console or menu is closed and a map is running.
Frames spent loading, paused, in a menu or unfocused are saved but left out of
the summary. Quitting saves what was recorded so far.

## Reading it

`interval` is the time from a frame's start to the next one's, and the stages
add up to it. Stages don't overlap: `csqc_draw` leaves out the 3D views that
CSQC renders, and `draw2d` leaves out everything drawn inside the screen update
that has its own stage.

- **These are CPU times.** The driver queues GL calls, so GPU work and driver
  overhead mostly show up in `swap`, or in `fence` with `gl_finish 2`. On macOS
  that is most of the frame. A low `view3d` doesn't mean the scene was cheap.
- `limiter` is time awake between frames: polling for the fps limit, and the
  network and input pumps of `cl_lowlatency`. `throttle` is time spent
  waiting for the next frame, asleep or spinning for the last stretch. `rejected`
  counts the wakeups that were too early for a frame.
- `net` includes parsing demo messages, and the CSQC callbacks that parsing runs.
- `gl_finish 2` is off in demos and with vsync, so `fence` only appears in live
  captures without vsync.

## Comparing two builds

```
python3 Misc/performance/framecapture_compare.py --old a*.csv --new b*.csv
```

Use the same timedemo, at least five runs of each, alternating between the
builds. Runs of one build differ by a few percent, more as the computer warms up.
Files that don't hold the same frames are refused, and settings that differ
between them are listed.

Recording costs about 30 clock reads a frame. On an M1 Pro, demo3 ran within
0.5% of a build without the feature, which is within the noise.
