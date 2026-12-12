// No CSQC_DrawHud. The native HUD must still dispatch this callback every frame.
float score_frames;
void(vector size, float shown) CSQC_DrawScores =
{
	score_frames += 1;
	if (score_frames == 1)
	{
		st_eqf("scores/initial", shown, 0);
		st_ok("scores/viewport", size_x > 0 && size_y > 0);
		localcmd("+showscores\n");
	}
	if (shown || score_frames == 60)
	{
		st_ok("scores/tab", shown != 0);
		st_report("scores");
		localcmd("-showscores; quit\n");
	}
};
