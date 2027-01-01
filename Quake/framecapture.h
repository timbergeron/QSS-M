/*
Copyright (C) 2026 QSS-M contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

#ifndef FRAMECAPTURE_H
#define FRAMECAPTURE_H

/*
framecapture.c -- per-frame CPU timings, kept in memory  // woods #framecapture

One clock is always charged to exactly one stage. Entering a stage pauses the
one around it, so stages can nest (CSQC_UpdateView calls renderscene, drawing
the screen ends in a swap) without counting any time twice, and the stages of a
frame add up to its interval.
*/

typedef enum
{
	FC_OTHER,		// frame work outside of every stage below
	FC_INPUT,		// key and mouse events
	FC_COMMANDS,	// console commands, which include map loads
	FC_NET,			// reading server messages and sending moves
	FC_SERVER,		// local server frame
	FC_CSQC_PHYS,	// CSQC entity physics
	FC_CSQC_DRAW,	// CSQC view and HUD callbacks, without the 3D views they render
	FC_VIEW3D,		// 3D views, from the engine or from CSQC
	FC_DRAW2D,		// HUD, console, menus and post-processing
	FC_SWAP,		// SDL_GL_SwapWindow
	FC_FENCE,		// gl_finish 2 wait after the swap
	FC_PARTICLES,	// particle simulation
	FC_SOUND,
	FC_LIMITER,		// between frames and awake: fps limit polling, low latency pumps
	FC_THROTTLE,	// between frames in Host_Throttle: asleep, or spinning for the last stretch
	FC_NUMSTAGES
} fc_stage_t;

extern qboolean framecapture_active;	// only changes between frames, with no stage open

void FrameCapture_Push (fc_stage_t stage);
void FrameCapture_Pop (void);

// Main thread only. Every begin needs its end; a Host_Error between them is fine.
#define FRAMECAPTURE_BEGIN(stage)	do { if (framecapture_active) FrameCapture_Push (stage); } while (0)
#define FRAMECAPTURE_END()			do { if (framecapture_active) FrameCapture_Pop (); } while (0)

void FrameCapture_Init (void);
void FrameCapture_Shutdown (void);
void FrameCapture_FrameStart (void);	// a frame got past the fps limit
void FrameCapture_FrameEnd (void);
void FrameCapture_FrameRejected (void);	// woke up too early to run a frame
void FrameCapture_Unwind (void);		// after a longjmp out of open stages

#endif /* FRAMECAPTURE_H */
