/*
	csqc.qc -- CSQC half of the harness.

	Uses the "simple csqc" entry point (CSQC_DrawHud), so the engine still
	renders the world normally and the test grid is drawn as an overlay.
*/

float cq_frames;


// 0303a9d9 -- builtin_find must not report a number the current module has no
// handler for. It takes the name as a string, so nothing is declared here.
float(string builtinname) builtin_find = #0;

//======================================================================

void() cq_builtin_find =
{
	// ssqc-only: clientstat is PF_NoCSQC
	st_poisonf();
	st_eqf("builtin_find/ssqc-only-clientstat", builtin_find("clientstat"), 0);
	st_eqf("builtin_find/csqc-te_lightningblood", builtin_find("te_lightningblood"), 219);
	// present in csqc, so the number still comes back
	st_ok("builtin_find/csqc-drawpic", builtin_find("drawpic") != 0);
	st_poisonf();
	st_eqf("builtin_find/unknown-name", builtin_find("nosuchbuiltin"), 0);
};

// a8675028 -- both operate on qcvm->cursorforced, which is per-VM, so they are
// meaningful in CSQC and not just the menu.
void() cq_mousetarget =
{
	setmousetarget(2);
	st_eqf("mousetarget/forced", getmousetarget(), 2);
	setmousetarget(1);
	st_eqf("mousetarget/released", getmousetarget(), 1);
};

// 20d62460 -- frameduration left OFS_RETURN untouched for an invalid model or
// frame, so callers read whatever happened to be in the return global.
void() cq_frameduration =
{
	st_poisonf();
	st_eqf("frameduration/bad-modelindex", frameduration(9999, 0), 0);
	st_poisonf();
	st_eqf("frameduration/bad-frame", frameduration(1, 9999), 0);
};

// 8328e149 -- getsurfacenormal returns a vector but used to clear only its x
// component on the invalid path, leaving y/z stale from the previous call.
// The engine points world.modelindex at the worldmodel, so a loaded map gives
// us real brush geometry to query.
void() cq_surfaces =
{
	local float i, primed;
	local vector norm;

	st_ok("surface/numpoints-positive", getsurfacenumpoints(world, 0) > 0);
	st_poisonf();
	st_eqf("surface/numpoints-invalid", getsurfacenumpoints(world, 99999), 0);
	st_eqf("surface/negative-index", getsurfacenumpoints(world, -1), 0);
	st_eqf("surface/nonfinite-index", getsurfacenumtriangles(world, stof("nan")), 0);
	st_eqs("surface/negative-texture", getsurfacetexture(world, -1), "");
	st_eqv("surface/negative-point", getsurfacepoint(world, 0, -1), '0 0 0');
	st_eqv("surface/negative-triangle", getsurfacetriangle(world, 0, -1), '0 0 0');
	st_eqv("surface/negative-attribute", getsurfacepointattribute(world, 0, 0, -1), '0 0 0');
	st_eqv("surface/negative-normal", getsurfacenormal(world, -1), '0 0 0');

	// find a surface whose normal has a non-zero y or z, so that a partial
	// clear of the return would leave detectable residue in the next call
	while (i < 256 && !primed)
	{
		norm = getsurfacenormal(world, i);
		if (norm_y != 0 || norm_z != 0)
			primed = 1;
		else
			i = i + 1;
	}
	st_ok("surface/found-oblique-normal", primed);
	st_ok("surface/normal-is-unit", fabs(vlen(norm) - 1) < 0.01);

	// prime OFS_RETURN with that normal, then ask for a surface that does not
	// exist: the whole vector must be cleared, not just its x component
	getsurfacenormal(world, i);
	st_eqv("surface/invalid-normal-fully-cleared",
		getsurfacenormal(world, 99999), '0 0 0');
	// and again from a poisoned return, so this does not rely on the priming call
	st_poisonv();
	st_eqv("surface/invalid-normal-from-poison",
		getsurfacenormal(world, 99999), '0 0 0');
};

void() cq_tag =
{
	local entity e = spawn();
	e.modelindex = getmodelindex("progs/hq_tag.md3");
	e.origin = '10 20 30';
	e.frame2 = 1;
	e.lerpfrac = 0.5;
	e.scale = 2;
	st_eqf("tag/index", gettagindex(e, "tag_test"), 1);
	v_forward = '0 1 0';
	v_right = '1 0 0';
	v_up = '0 0 1';
	st_eqv("tag/position", rotatevectorsbytag(e, 1), '6 24 36');
	st_eqv("tag/forward", v_forward, '-2 0 0');
	st_eqv("tag/right", v_right, '0 2 0');
	st_eqv("tag/up", v_up, '0 0 2');
	st_eqv("tag/missing", rotatevectorsbytag(e, 2), e.origin);
	st_eqv("tag/unchanged", v_forward, '-2 0 0');
	remove(e);
};

void() cq_selftest =
{
	cq_hash();
	st_roundedrect();
	st_bufstr_find();
	cq_parity_models();
	cq_parity_tokens();
	cq_parity_extensions();
	cq_surfaces();
	cq_builtin_find();
	cq_mousetarget();
	cq_frameduration();
	cq_pic_present();
	cq_pic_missing();
	cq_pic_default_flags();
	cq_pic_flag_reuse();
	st_serverkeyfloat();
	st_eqf("serverkey/maxplayers", serverkeyfloat("maxplayers", -1), maxclients);
	st_eqf("serverkey/pausestate", serverkeyfloat("pausestate", -1), 0);
	st_ok("serverkey/protocol", serverkey("protocol") != "");
	st_eqs("instr/match", instr("a-b-c", "-", "b"), "-b-c");
	st_eqs("instr/miss", instr("abc", "B"), "");
	st_eqf("pad/unsupported", gp_getlayout(1), 0);
	st_ok("pad/layout", gp_getlayout(0) >= 0 && gp_getlayout(0) <= 4);
	cq_tag();
	st_eqs("serverkey/constate-active", serverkey("constate"), "active");
	st_getgamedirinfo();
	st_setkeybind();
	st_findkeysforcommand();
	st_numbering_shared();
	st_report("csqc");
	localcmd("quit\n");
};

//======================================================================

// quit is queued rather than immediate, so several more frames run after we ask
// for it. Without this the picture modes would report again on each of them and
// the runner would see duplicate test names.
float cq_reported;

void() cq_finish =
{
	if (cq_reported)
		return;
	cq_reported = TRUE;
	st_report("csqc");
	localcmd("quit\n");
};

void(vector virtsize, float showscores) CSQC_DrawHud =
{
	cq_frames = cq_frames + 1;

	if (autocvar_hq_pic_stress)
	{
		if (cq_frames == 60)
		{
			cq_pic_stress();
			cq_finish();
		}
	}
	else if (autocvar_hq_pic_recovery)
	{
		if (cq_frames >= 60)
		{
			cq_pic_recovery_poll();
			if (cq_late_done)
				cq_finish();
		}
	}
	else if (autocvar_hq_model_stress)
	{
		if (cq_frames == 60)
		{
			cq_model_stress();
			cq_finish();
		}
	}
	else if (autocvar_hq_model_recovery)
	{
		if (cq_frames >= 60)
		{
			cq_model_recovery();
			if (cq_model_done) cq_finish();
		}
	}
	else if (autocvar_hq_csqc_selftest && cq_frames == 60)
	{
		st_client_ui_globals(virtsize);
		cq_selftest();
	}

	RotPic_DrawTests(virtsize);
	Parity_DrawTests('360 72 0');
};

void(float apilevel, string enginename, float engineversion) CSQC_Init =
{
	print("csqcharness: csqc loaded on ", enginename, "\n");
};
