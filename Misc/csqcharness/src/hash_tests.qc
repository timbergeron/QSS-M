// FTE_QC_HASHTABLES plus QSS-M's implementation of the optional visitor.
hashtable ht;
float ht_visits, ht_sum;
void(string key, __variant val) ht_visit =
{
	ht_visits += 1;
	if (key == "score")
		ht_sum += (float)val;
};
void(string key, __variant val) ht_destroy =
{
	ht_visits += 1;
	hash_destroytab(ht);
	ht = hash_createtab(4);
	hash_add(ht, "reused", '1 2 3');
};

void() cq_hash =
{
	local float i;
	st_ok("hash/extension", checkextension("FTE_QC_HASHTABLES"));
	st_ok("hash/callback-present", checkbuiltin(hash_getcb));
	ht = hash_createtab(4, EV_FLOAT);
	st_ok("hash/create", ht != 0);
	hash_add(ht, "score", 1);
	hash_add(ht, "score", 2);
	hash_add(ht, "score", 3, HASH_ADD);
	hash_add(ht, "score", '7 8 9', HASH_ADD | EV_VECTOR);
	st_eqv("hash/newest", (vector)hash_get(ht, "score"), '7 8 9');
	st_eqf("hash/filtered-index", (float)hash_get(ht, "score", 99, EV_FLOAT, 1), 2);
	st_eqf("hash/default-replaces", (float)hash_get(ht, "score", 99, EV_FLOAT, 2), 99);
	st_eqv("hash/delete", (vector)hash_delete(ht, "score"), '7 8 9');
	hash_add(ht, "other", 9);
	ht_visits = ht_sum = 0;
	hash_getcb(ht, ht_visit, strcat("sc", "ore"));
	st_eqf("hash/filtered-visits", ht_visits, 2);
	st_eqf("hash/callback-values", ht_sum, 5);
	ht_visits = 0;
	hash_getcb(ht, ht_visit);
	st_eqf("hash/all-visits", ht_visits, 3);
	ht_visits = 0;
	hash_getcb(ht, ht_destroy);
	st_eqf("hash/stop-after-mutation", ht_visits, 1);
	st_eqv("hash/recreated", (vector)hash_get(ht, "reused"), '1 2 3');
	hash_destroytab(ht);
	st_eqf("hash/destroyed", (float)hash_get(ht, "score", 42), 42);
	st_eqf("hash/nonfinite", hash_createtab(stof("nan")), 0);
	st_eqf("hash/oversize", hash_createtab(65537), 0);

	ht = hash_createtab(0, EV_STRING);
	hash_add(ht, "", "ignored");
	hash_add(ht, strcat("te", "am"), strcat("bl", "ue"));
	for (i = 0; i < 512; i += 1)
		ftos(i);
	st_eqs("hash/owned", (string)hash_get(ht, "team"), "blue");
	st_eqs("hash/case-sensitive", (string)hash_get(ht, "Team", "missing"), "missing");
	st_eqs("hash/bad-index", hash_getkey(ht, -1), "");
	st_eqs("hash/empty-key", (string)hash_get(ht, "", "missing"), "missing");
	st_eqs("hash/key", hash_getkey(ht, 0), "team");
	st_eqs("hash/end", hash_getkey(ht, 1), "");
	st_eqs("hash/delete-string", (string)hash_delete(ht, "team"), "blue");
	hash_destroytab(ht);
	hash_add(gamestate, "hq", "active");
	hash_destroytab(gamestate);
	st_eqs("hash/gamestate", (string)hash_delete(gamestate, "hq"), "active");
};
