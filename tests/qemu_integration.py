#!/usr/bin/env python3
"""qemu-arm integration tests for aetuner / aetuner-mock / aeprobe (handoff 6.2).

python3 -I tests/qemu_integration.py --rootfs <qemu root with lib/ app/> --bin bin
"""
import argparse, json, os, signal, subprocess, sys, tempfile, time, urllib.request, urllib.error

ap = argparse.ArgumentParser()
ap.add_argument("--rootfs", required=True)
ap.add_argument("--bin", default="bin")
ap.add_argument("--port", type=int, default=18899)
args = ap.parse_args()
QEMU = ["qemu-arm", "-L", args.rootfs]
BIN = os.path.abspath(args.bin)
W = tempfile.mkdtemp(prefix="aetuner_it_")
PASS = FAIL = 0


def check(cond, msg):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  ok   " + msg)
    else:
        FAIL += 1
        print("  FAIL " + msg)


def http(method, path, body=None, token=None, port=None):
    port = port or args.port
    data = body.encode() if isinstance(body, str) else body
    req = urllib.request.Request("http://127.0.0.1:%d%s" % (port, path), data=data, method=method)
    if body is not None:
        req.add_header("Content-Type", "application/x-www-form-urlencoded")
    if token:
        req.add_header("X-Token", token)
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            raw = r.read().decode()
            return r.status, (json.loads(raw) if r.headers.get("Content-Type", "").startswith("application/json") else raw), dict(r.headers)
    except urllib.error.HTTPError as e:
        raw = e.read().decode()
        try:
            return e.code, json.loads(raw), dict(e.headers)
        except ValueError:
            return e.code, raw, dict(e.headers)


def write_conf(name, **kv):
    p = os.path.join(W, name)
    base = dict(http_port=args.port, watch_interval_ms=300, settle_delay_s=0, mock_revert_s=3,
                orig_file=os.path.join(W, name + ".orig"), restore_on_exit=1, hold_ms=1000, hold_max_ms=6000,
                state_file=os.path.join(W, name + ".state"), ctl_socket=os.path.join(W, name + ".sock"))
    base.update(kv)
    with open(p, "w") as f:
        f.write("# test config\n")
        for k, v in base.items():
            f.write("%s=%s\n" % (k, v))
    return p


def start(binary, conf, *extra, port=None, env=None):
    log = open(os.path.join(W, os.path.basename(conf) + ".log"), "w")
    e = dict(os.environ)
    e.update(env or {})
    p = subprocess.Popen(QEMU + [os.path.join(BIN, binary), "-c", conf, "--lock", os.path.join(W, "lock")] + list(extra),
                         stdout=log, stderr=subprocess.STDOUT, env=e)
    deadline = time.time() + 15
    while time.time() < deadline:
        try:
            http("GET", "/api/status", port=port)
            return p, log.name
        except Exception:
            if p.poll() is not None:
                break
            time.sleep(0.2)
    return p, log.name


def stop(p, sig=signal.SIGTERM):
    p.send_signal(sig)
    try:
        return p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        p.kill()
        return None


def run(cmd, timeout=30, env=None):
    e = dict(os.environ)
    e.update(env or {})
    r = subprocess.run(QEMU + cmd, capture_output=True, text=True, timeout=timeout, env=e)
    return r.returncode, r.stdout + r.stderr


def wait_for(fn, timeout, step=0.2):
    end = time.time() + timeout
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(step)
    return None


print("== 1. aetuner-mock daemon: API, validation, persistence, watch loop")
conf = write_conf("mock.conf")
p, logf = start("aetuner-mock", conf)
check(p.poll() is None, "daemon running")
s, st, hdr = http("GET", "/api/status")
check(s == 200 and st["ok"] and st["backend"] == "mock", "GET /api/status 200, backend mock")
check(hdr.get("Access-Control-Allow-Origin") == "*", "CORS header present")
for k in ("exp_time_us", "again", "dgain", "ispdgain", "sysgain", "iso", "ave_lum", "hist_error", "exposure_is_max",
          "fps", "enforcing", "overwrite_count", "last_overwrite_ts", "uptime_s", "backend"):
    check(k in st, "status has '%s'" % k)
check(st["range_max_us"] == 30060, "initial apply: ExpTimeRange.Max 10000 -> 30060 (3 x 10 ms + 2 lines, Lines500ms 16890)")
check(st["target"]["route"].startswith("30:1024:1024:1024;30060:1024:1024:1024;30060:31744"), "auto route generated: " + st["target"]["route"])
check(29900 <= st["exp_time_us"] <= 30000 and st["sysgain"] < 30000,
      "mock AE (device quantisation): shutter %d us = 3 periods, gain lower (sysgain %d vs ~55636 before)" % (st["exp_time_us"], st["sysgain"]))
check(st.get("exp_eff_us") == 30000 and st.get("lines_per_500ms") == 16890, "status: expected AE limit 30000 us, Lines500ms 16890")
st = wait_for(lambda: (lambda x: x if x.get("exp_limit_ok") in (0, 1) else None)(http("GET", "/api/status")[1]), 8)
check(st is not None and st["exp_limit_ok"] == 1 and 29900 <= st["effective_exp_max_us"] <= 30000,
      "effectiveness check: Query route max %s us == expected (%s)" % (st and st.get("effective_exp_max_us"), st and st.get("exp_limit_msg")))
s, c, _ = http("GET", "/api/config")
check(s == 200 and c["config"]["exp_max_us"] == 40000 and c["config"]["ae_mode"] == "fixfps", "GET /api/config")
s, raw, _ = http("GET", "/api/raw")
check(s == 200 and raw["ISP_EXPOSURE_ATTR_S"]["stAuto"]["stExpTimeRange"]["u32Max"] == 30060 and
      len(raw["ISP_EXPOSURE_ATTR_S"]["stAuto"]["au8Weight"]) == 15 and raw["ISP_AE_ROUTE_EX_S"]["u32TotalNum"] == 5, "GET /api/raw full structs")
s, o, _ = http("GET", "/api/orig")
check(s == 200 and o["exp"]["stAuto"]["stExpTimeRange"]["u32Max"] == 10000 and o["route_ex"]["u32TotalNum"] == 5, "GET /api/orig = robcat snapshot")
check(os.path.exists(os.path.join(W, "mock.conf.orig")), "snapshot file written")
stt = open(os.path.join(W, "mock.conf.state")).read() if os.path.exists(os.path.join(W, "mock.conf.state")) else ""
check("exp.raw=" in stt and "hist.exp_max_us=30060" in stt and "hist.route=" in stt, "tmpfs state: baseline + history of our writes")
s, h, _ = http("GET", "/")
check(s == 200 and "<title>aetuner</title>" in h, "GET / serves web UI")
s, e, _ = http("GET", "/api/nope")
check(s == 404, "unknown endpoint 404")

conf_before = open(conf).read()
for bad in ("exp_max_us=abc", "again_max=10", "ae_mode=turbo", "nosuchkey=1", "exp_min_us=50000",
            "route_mode=custom&route=30:1024:1024:1024;20000:8192:1024:1024", "ispdgain_max=999999", ""):
    s, r, _ = http("POST", "/api/config", bad)
    check(s == 400 and not r["ok"], "POST /api/config '%s' -> 400 (%s)" % (bad, r.get("error", "")[:60]))
s, st2, _ = http("GET", "/api/status")
check(st2["range_max_us"] == 30060 and open(conf).read() == conf_before, "invalid requests changed nothing")

s, r, _ = http("POST", "/api/config", "antiflicker_en=0&persist=0")
check(s == 200 and r["ok"] and r["applied"] and not r["saved"], "POST antiflicker_en=0 persist=0 applied, not saved")
s, st, _ = http("GET", "/api/status")
check(st["range_max_us"] == 40000 and 39900 <= st["exp_time_us"] <= 40000, "antiflicker off -> ~40 ms in effect (sensor max 1349 lines = %d us)" % st["exp_time_us"])
check(open(conf).read() == conf_before, "persist=0 left the file alone")
s, r, _ = http("POST", "/api/config?exp_max_us=35000", "dgain_max=8192")
check(s == 200 and r["saved"], "query+form params, persisted")
txt = open(conf).read()
check("exp_max_us=35000" in txt and "dgain_max=8192" in txt and "antiflicker_en=0" in txt, "config file rewritten atomically with new values")
check(not os.path.exists(conf + ".tmp"), "no temp file left")

# watch loop: mock emulates robcat SetDayParam every 3 s
ov0 = http("GET", "/api/status")[1]["overwrite_count"]
st = wait_for(lambda: (lambda x: x if x["overwrite_count"] > ov0 else None)(http("GET", "/api/status")[1]), 8)
check(st is not None, "robcat revert detected (overwrite_count %d -> %s)" % (ov0, st and st["overwrite_count"]))
if st:
    check("exp_max_us 10000->35000" in st["last_overwrite"] or "route_ex" in st["last_overwrite"], "logged what robcat changed: " + st["last_overwrite"])
    t0 = time.time()
    st3 = wait_for(lambda: (lambda x: x if x["range_max_us"] == 35000 else None)(http("GET", "/api/status")[1]), 3, 0.05)
    check(st3 is not None, "re-applied within the watch interval (%.2fs after detection)" % (time.time() - t0))
time.sleep(4)
st = http("GET", "/api/status")[1]
log = open(logf).read()
reverts = log.count("SetDayParam emulated")
check(st["overwrite_count"] <= 2 * reverts + 1, "comp/EVBias jitter (ISO thread) not counted as overwrite (%d overwrites, %d reverts)" % (st["overwrite_count"], reverts))
check(st["range_max_us"] == 35000, "still enforced")

# slow shutter
s, r, _ = http("POST", "/api/config", "ae_mode=slowshutter&persist=0")
check(s == 200 and r["target"]["exp_max_us"] == 80000 and r["target"]["ae_mode"] == 0 and r["target"]["gain_threshold"] == 32768, "slowshutter target 80 ms, gain threshold 32768")
st = http("GET", "/api/status")[1]
check(st["fps"] < 25 and st["exp_time_us"] > 40000, "mock: frame rate drops in slow shutter (fps %.2f, exp %d)" % (st["fps"], st["exp_time_us"]))
s, r, _ = http("POST", "/api/config", "ae_mode=fixfps&persist=0&antiflicker_en=1&exp_max_us=40000")
check(s == 200 and http("GET", "/api/status")[1]["fps"] == 25, "back to fixfps 25")
check(r["target"]["exp_max_us"] == 30060, "fixfps after slowshutter: frame cap uses nominal 25 fps, not the slow fps (%d)" % r["target"]["exp_max_us"])
http("POST", "/api/config", "antiflicker_en=0&exp_max_us=35000&persist=0")

# P0-2/P0-3 in the daemon: robcat's stale Set re-writes OUR previous values (30060 + af on)
s, r, _ = http("POST", "/api/config", "mock_race=1&exp_max_us=25000&persist=0")
st = wait_for(lambda: (lambda x: x if x["range_max_us"] == 25000 and x["overwrite_count"] > 0 else None)(http("GET", "/api/status")[1]), 4, 0.1)
time.sleep(1.5)
st = http("GET", "/api/status")[1]
o = http("GET", "/api/orig")[1]
log = open(logf).read()
check("stale Set emulated" in log and st["range_max_us"] == 25000, "stale robcat Set after our Set is re-written (range_max %d)" % st["range_max_us"])
check(o["exp"]["stAuto"]["stExpTimeRange"]["u32Max"] == 10000, "our own old value re-written by robcat is NOT learnt as robcat's (orig max %d)" %
      o["exp"]["stAuto"]["stExpTimeRange"]["u32Max"])
http("POST", "/api/config", "exp_max_us=35000&persist=0")

# restore / enable
http("POST", "/api/config", "mock_race=1&mock_revert_s=0&persist=0")   # robcat's stale Set will undo the restore once
s, r, _ = http("POST", "/api/restore", "")
st = http("GET", "/api/status")[1]
check(s == 200 and r["ok"] and st["enable"] == 0 and not st["enforcing"] and st["guard_active"] == 1, "POST /api/restore ok, enable=0, guard running")
st = wait_for(lambda: (lambda x: x if x["guard_active"] == 0 else None)(http("GET", "/api/status")[1]), 6, 0.2)
raw = http("GET", "/api/raw")[1]
log = open(logf).read()
check(st is not None and "reverted again by someone else" in log and "restore guard: robcat values stable" in log,
      "restore guard re-wrote robcat's values after the stale Set, then stopped")
check(raw["ISP_EXPOSURE_ATTR_S"]["stAuto"]["stExpTimeRange"]["u32Max"] == 10000 and raw["ISP_EXPOSURE_ATTR_S"]["stAuto"]["stDGainRange"]["u32Max"] == 128000, "robcat values back")
check([n["u32IntTime"] for n in raw["ISP_AE_ROUTE_EX_S"]["astRouteExNode"]] == [30, 30, 10000, 10000, 10000], "factory route back")
s, r, _ = http("GET", "/api/restore")
check(s == 405, "GET /api/restore -> 405")
s, r, _ = http("POST", "/api/enable?on=1", "")
check(s == 200 and r["ok"] and r["enable"] == 1 and http("GET", "/api/status")[1]["range_max_us"] == 35000, "POST /api/enable?on=1 re-applies")
s, r, _ = http("POST", "/api/enable?on=7", "")
check(s == 400, "enable on=7 -> 400")

rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--http", "GET", "/api/status"])
check(rc == 0 and json.loads(out)["ok"], "--http GET client")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--http", "POST", "/api/config", "speed=70&persist=0"])
check(rc == 0 and json.loads(out)["target"]["mask"] & (1 << 13), "--http POST client (speed controlled)")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--http", "POST", "/api/config", "speed=999"])
check(rc == 1 and "out of range" in out, "--http client exit 1 on HTTP 400")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "-p", "1", "--http", "GET", "/api/status"])
check(rc == 0 and json.loads(out)["ok"], "--http works over the AF_UNIX control socket alone (TCP port wrong = lo down)")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--set", "ctl_socket=" + os.path.join(W, "none.sock"), "--http", "GET", "/api/status"])
check(rc == 0 and json.loads(out)["ok"], "--http falls back to TCP when the socket is missing")
t0 = time.time()
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "-p", "1", "--set", "ctl_socket=" + os.path.join(W, "none.sock"),
               "--http", "GET", "/api/status"])
check(rc == 2 and time.time() - t0 < 12, "--http client exit 2 when nothing listens, no hang (%.1fs)" % (time.time() - t0))
http("POST", "/api/config", "speed=keep&mock_race=2&mock_revert_s=0&persist=0")   # two stale Sets right after the exit restore
rc = stop(p)
log = open(logf).read()
check(rc == 0, "SIGTERM -> exit 0 (rc=%s)" % rc)
check("restored robcat values (exit)" in log, "restore_on_exit wrote snapshot back")
check("exit: robcat reverted the write 2 time(s)" in log, "exit restore held against 2 stale robcat Sets")
check(not os.path.exists(os.path.join(W, "mock.conf.sock")), "control socket removed on exit")
check("HI_MPI" not in log or "Init" not in log, "no Init calls in log")

print("== 2. token")
conf = write_conf("tok.conf", http_token="s3cret")
p, logf = start("aetuner-mock", conf)
s, r, _ = http("GET", "/api/status")
check(s == 401, "no token -> 401")
s, r, _ = http("GET", "/api/status", token="s3cret")
check(s == 200, "X-Token header -> 200")
s, r, _ = http("GET", "/api/status?token=s3cret")
check(s == 200, "token= query -> 200")
s, r, _ = http("GET", "/api/config?token=s3cret")
check(r["config"]["http_token"] == "***", "token masked in /api/config")
s, r, _ = http("GET", "/")
check(s == 200, "web page served without token")
print("== 3. second instance is refused (lock)")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock"), "-p", "18898"])
check(rc == 5 and "another aetuner is running" in out, "second daemon exits 5")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock"), "--once"])
check(rc == 5, "--once refused while daemon runs")
stop(p, signal.SIGINT)
check(p.returncode == 0, "SIGINT -> exit 0")

print("== 4. --once / --dry-run / --restore / errors")
conf = write_conf("once.conf")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock2"), "--once", "--dry-run"])
check(rc == 0 and "DRY-RUN SetExposureAttr: exp_max_us 10000->30060" in out and "DRY-RUN SetAERouteAttrEx" in out, "--dry-run prints diff only")
check(not os.path.exists(os.path.join(W, "once.conf.orig")), "--dry-run writes no snapshot file")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock2"), "--once", "--set", "exp_max_us=40000", "--set", "antiflicker_en=0"])
check(rc == 0 and "RESULT: OK exp_max=40000" in out, "--once --set applies (" + out.strip().splitlines()[-1] + ")")
check(os.path.exists(os.path.join(W, "once.conf.orig")), "--once wrote snapshot file")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock2"), "--once", "--restore"])
check(rc == 0 and "RESULT: OK restore" in out, "--once --restore from file")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--once", "--set", "exp_max_us=zzz"])
check(rc == 3, "bad --set -> exit 3")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", os.path.join(W, "missing.conf"), "--print-config"])
check(rc == 0 and "exp_max_us=40000" in out and "http_port=8899" in out, "--print-config shows defaults")
bad = os.path.join(W, "bad.conf")
open(bad, "w").write("exp_max_us=1\nexp_min_us=100\n")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", bad, "--once"])
check(rc == 3, "invalid config file -> exit 3")

print("== 4b. P0-2 race: --once / --once --restore hold against robcat's stale Set (shared mock ISP)")
M = os.path.join(W, "isp.mock")
conf = write_conf("race.conf", hold_ms=1000)
L = ["--lock", os.path.join(W, "lock4")]
mk = lambda *a, env=None: run([os.path.join(BIN, "aetuner-mock"), "-c", conf] + L + list(a), env=dict({"AETUNER_MOCK_STATE": M}, **(env or {})))
rc, out = mk("--once", env={"AETUNER_MOCK_RACE": "2"})
check(rc == 0 and "robcat reverted the write 2 time(s)" in out, "--once re-writes after 2 stale Sets: " + out.strip().splitlines()[-1])
rc, out = mk("--once", "--dry-run")
check(rc == 0 and "DRY-RUN Set" not in out, "state after --once == target (no diff in a fresh process)")
rc, out = mk("--once", "--restore", env={"AETUNER_MOCK_RACE": "1"})
check(rc == 0 and "RESULT: OK restore" in out and "reverted the write 1 time(s)" in out, "--once --restore held against a stale Set")
rc, out = mk("--once", "--restore", "--dry-run")
check(rc == 0 and "DRY-RUN Set" not in out, "factory state after restore")

rc, out = mk("--once", "--set", "route_mode=custom", "--set", "route=30:1024:1024:1024;30000:1024:1024:1024;30000:31744:1024:1024")
check(rc == 0 and "route node 1: 30000 us is only 20000 us in effect with antiflicker (use 30060)" in out and "measured 19982" in out,
      "P0-1 regression: a 30000 us route node (1.0.0) is flagged; mock AE (device model) gives 19982 us")
mk("--once", "--restore")

print("== 4c. P0-3 baseline: polluted live values are corrected from the tmpfs state")
rc, out = mk("--once", "--set", "antiflicker_en=0")
check(rc == 0 and "exp_max=40000" in out, "--once af0 applied (exp 40000, antiflicker 0)")
# robcat's stale Set undid our restore: the ISP still runs our values, robcat's thread has the factory route
rc, out = mk("--once", "--restore", "--set", "hold_ms=0", env={"AETUNER_MOCK_RACE": "0"})
check(rc == 0, "restore")
rc, out = mk("--once", "--set", "antiflicker_en=0", "--set", "route_mode=keep")    # leaves exp ours, route factory
os.unlink(os.path.join(W, "race.conf.orig"))                                       # prove the state file is used
p, logf = start("aetuner-mock", conf, "--set", "mock_revert_s=0", "--set", "antiflicker_en=1", env={"AETUNER_MOCK_STATE": M})
o = http("GET", "/api/orig")[1]
log = open(logf).read()
check(o["exp"]["stAuto"]["stExpTimeRange"]["u32Max"] == 10000 and o["exp"]["stAuto"]["stAntiflicker"]["bEnable"] == 1,
      "baseline = robcat's (max %d, antiflicker %d), not the polluted live values" %
      (o["exp"]["stAuto"]["stExpTimeRange"]["u32Max"], o["exp"]["stAuto"]["stAntiflicker"]["bEnable"]))
check("baseline corrected from state" in log and "antiflicker_en 0->1" in log, "correction logged")
check(os.path.exists(os.path.join(W, "race.conf.orig")), "orig_file re-written from the resolved baseline")
stop(p)

print("== 5. full aetuner binary: mock backend works, mpi/vreg fail gracefully in qemu")
rc, out = run([os.path.join(BIN, "aetuner"), "--backend", "mock", "-c", conf, "--lock", os.path.join(W, "lock3"), "--once", "--dry-run"])
check(rc == 0 and "DRY-RUN" in out, "aetuner --backend mock --dry-run --once (MPI libs loaded fine)")
t0 = time.time()
rc, out = run([os.path.join(BIN, "aetuner"), "-c", conf, "--lock", os.path.join(W, "lock3"), "--once"], timeout=30)
check(rc == 2 and "/dev/isp_dev not accessible" in out and time.time() - t0 < 10, "aetuner (mpi) without /dev/isp_dev -> exit 2 quickly")
rc, out = run([os.path.join(BIN, "aetuner"), "-c", conf, "--lock", os.path.join(W, "lock3"), "--backend", "vreg", "--once"], timeout=30)
check(rc == 2 and "cannot locate" in out, "aetuner --backend vreg -> exit 2")
rc, out = run([os.path.join(BIN, "aetuner"), "-c", conf, "--lock", os.path.join(W, "lock3"), "-p", "18897"], timeout=30)
check(rc == 2, "aetuner daemon (mpi) exits 2, no hang")
rc, out = run([os.path.join(BIN, "aeprobe"), "--samples", "0"], timeout=30)
check(rc == 1 and "PROBE: FAIL" in out, "aeprobe in qemu: reports FAIL, exits 1, no crash")
rc, out = run([os.path.join(BIN, "aetuner"), "--version"])
check(rc == 0 and "mpi vreg mock" in out, "aetuner --version lists backends")

print("\nintegration: %d passed, %d failed  (work dir %s)" % (PASS, FAIL, W))
sys.exit(1 if FAIL else 0)
