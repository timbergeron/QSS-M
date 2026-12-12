// Reuse the selected map so this works with any harness basedir.
float hashframes;
void(vector size, float shown) CSQC_DrawHud =
{
	local hashtable tab;
	local float stage;
	if (++hashframes != 12)
		return;
	stage = cvar("hq_hash_stage");
	tab = hash_createtab(4);
	if (!stage)
	{
		// Leave the ordinary table allocated for VM shutdown.
		tab.s["local"] = "first";
		gamestate.s["saved"] = "first";
		gamestate.f["count"] = 7;
		gamestate.v["pos"] = '1 2 3';
		cvar_set("hq_hash_stage", "1");
		localcmd(strcat("changelevel ", mapname, "\n"));
	}
	else if (stage == 1)
	{
		// Report all results from the final VM so the runner can reconcile totals.
		cvar_set("hq_hash_persist", ftos(gamestate.s["saved"] == "first" &&
			gamestate.f["count"] == 7 && gamestate.v["pos"] == '1 2 3'));
		cvar_set("hq_hash_reset", ftos((float)tab == 1 && tab.s["local"] == ""));
		cvar_set("hq_hash_stage", "2");
		localcmd(strcat("disconnect; map ", mapname, "\n"));
	}
	else
	{
		st_eqf("hash/changelevel", cvar("hq_hash_persist"), 1);
		st_eqf("hash/vm-cleanup", cvar("hq_hash_reset"), 1);
		st_eqs("hash/disconnect", gamestate.s["saved"], "");
		st_report("hashmaps");
		localcmd("quit\n");
	}
};
