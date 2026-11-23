WL_KEYS=(pg_tps pg_lat_ms)

pg_unit() {
	systemctl list-units 'postgresql@*' --no-legend --plain | awk '{ print $1; exit }'
}

pg_scale() {
	((SHORT)) && echo 10 || echo 100
}

wl_secs() {
	((SHORT)) && echo 5 || echo 60
}

wl_target() {
	local unit
	unit=$(pg_unit)
	[[ -n $unit ]] && echo "/sys/fs/cgroup$(systemctl show -p ControlGroup --value "$unit")"
}

wl_prepare() {
	local scale
	scale=$(pg_scale)
	[[ -n $(pg_unit) ]] || systemctl start postgresql || return 1
	[[ -n $(pg_unit) ]] || return 1
	[[ $(cat "$STATE/pg_scale" 2>/dev/null) == "$scale" ]] && return 0
	sudo -u postgres dropdb --if-exists pgbench || return 1
	sudo -u postgres createdb pgbench || return 1
	echo "pgbench: initializing scale $scale"
	sudo -u postgres pgbench -i -q -s "$scale" pgbench >"$STATE/pg_init.log" 2>&1 || return 1
	echo "$scale" >"$STATE/pg_scale"
}

wl_run() {
	local dur clients threads
	dur=$(wl_secs)
	clients=$((NCPU < 64 ? NCPU : 64))
	threads=$((clients / 4 > 0 ? clients / 4 : 1))
	sudo -u postgres pgbench -S -c "$clients" -j "$threads" -T "$dur" pgbench >"$OUT/pgbench.log" 2>&1 || return 1
	metric pg_tps "$(awk '/^tps = / { print $3; exit }' "$OUT/pgbench.log")"
	metric pg_lat_ms "$(awk '/^latency average = / { print $4; exit }' "$OUT/pgbench.log")"
}
