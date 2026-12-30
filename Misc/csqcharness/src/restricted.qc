/*
	restricted.qc -- a HUD the server never approved. The runner connects it to a
	dedicated server that has no csprogs, so the engine loads it without access to
	game state.

	A restricted module may see that a trace was blocked, but not by which entity
	(trace_networkentity reads 0). Setting .entnum on its own entity must therefore
	change nothing: otherwise trying each number in turn would name the blocker.
*/
#define RS_SPAWN	'544 288 33'	// info_player_start in start.bsp, where the player stands
#define RS_NUMBERS	64

float rs_frames, rs_approved;

float(entity mover, float number) rs_trace =
{
	mover.entnum = number;
	traceline(RS_SPAWN + '0 0 56', RS_SPAWN, FALSE, mover);
	return trace_fraction;
};

float(entity mover, float number) rs_pmove =
{
	mover.entnum = number;
	mover.movetype = MOVETYPE_WALK;
	mover.flags = 0;
	setsize(mover, '-16 -16 -24', '16 16 32');
	setorigin(mover, RS_SPAWN + '0 0 60');
	mover.velocity = '0 0 -400';
	input_angles = input_movevalues = '0 0 0';
	input_buttons = 0;
	input_timelength = 0.05;
	runstandardplayerphysics(mover);
	return mover.origin_z;
};

void() rs_tests =
{
	local entity mover = spawn();
	local float i, fraction, height, tracediffs = 0, movediffs = 0;

	st_eqf("restricted/not-approved", rs_approved, 0);
	traceline(RS_SPAWN + '0 0 56', RS_SPAWN, TRUE, mover);
	st_eqf("restricted/path-clear-of-world", trace_fraction, 1);
	fraction = rs_trace(mover, 0);
	st_ok("restricted/trace-blocked-by-player", fraction < 1);
	st_eqf("restricted/trace-hides-entity", trace_networkentity, 0);
	height = rs_pmove(mover, 0);
	for (i = 1; i <= RS_NUMBERS; i++)
	{
		if (rs_trace(mover, i) != fraction)
			tracediffs = tracediffs + 1;
		if (fabs(rs_pmove(mover, i) - height) > 1)
			movediffs = movediffs + 1;
	}
	st_eqf("restricted/entnum-cannot-identify-by-trace", tracediffs, 0);
	st_eqf("restricted/entnum-cannot-identify-by-movement", movediffs, 0);
	remove(mover);
	st_report("restricted");
	localcmd("quit\n");
};

void(vector size, float shown) CSQC_DrawHud =
{
	rs_frames = rs_frames + 1;
	if (rs_frames == 120)
		rs_tests();
};

void(float apilevel, string enginename, float engineversion) CSQC_Init =
{
	rs_approved = apilevel;
};
