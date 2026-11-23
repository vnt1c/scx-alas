import json
import subprocess
import sys


def snapshot():
    out = subprocess.run(["bpftool", "prog", "show", "-j"], capture_output=True,
                         text=True, check=True).stdout
    progs = {}
    for p in json.loads(out):
        if p.get("type") != "struct_ops":
            continue
        progs[str(p["id"])] = {
            "name": p.get("name", "?"),
            "run_cnt": p.get("run_cnt", 0),
            "run_time_ns": p.get("run_time_ns", 0),
        }
    return progs


def delta(before_path, after_path, out_path):
    with open(before_path) as f:
        before = json.load(f)
    with open(after_path) as f:
        after = json.load(f)
    rows = []
    for pid, a in after.items():
        b = before.get(pid, {"run_cnt": 0, "run_time_ns": 0})
        cnt = a["run_cnt"] - b["run_cnt"]
        ns = a["run_time_ns"] - b["run_time_ns"]
        rows.append((a["name"], cnt, ns))
    rows.sort()
    dispatch = [r for r in rows if r[0].endswith("_dispatch")]
    with open(out_path, "w") as f:
        f.write("name run_cnt run_time_ns ns_per_call\n")
        for name, cnt, ns in rows:
            f.write(f"{name} {cnt} {ns} {ns / cnt if cnt else 0:.1f}\n")
    if dispatch and dispatch[0][1] > 0:
        print(f"bpf_ns_dispatch={dispatch[0][2] / dispatch[0][1]:.1f}")
        print(f"bpf_dispatch_calls={dispatch[0][1]}")
    total_cnt = sum(r[1] for r in rows)
    if total_cnt:
        print(f"bpf_ns_per_callback={sum(r[2] for r in rows) / total_cnt:.1f}")


if __name__ == "__main__":
    if sys.argv[1] == "snapshot":
        json.dump(snapshot(), open(sys.argv[2], "w"))
    elif sys.argv[1] == "delta":
        delta(sys.argv[2], sys.argv[3], sys.argv[4])
