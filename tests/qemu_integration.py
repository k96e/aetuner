#!/usr/bin/env python3
"""qemu-arm integration tests for aetuner / aetuner-mock / aeprobe / aegrab (handoff 6.2).

python3 -I tests/qemu_integration.py --rootfs <qemu root with lib/ app/> --bin bin
python3 -I tests/qemu_integration.py --native --bin build/host/bin   (host-built aetuner-mock, no qemu;
                                                                       section 5 needs the ARM binaries and is skipped)
"""
import argparse, json, os, signal, subprocess, sys, tempfile, time, urllib.request, urllib.error

ap = argparse.ArgumentParser()
ap.add_argument("--rootfs")
ap.add_argument("--native", action="store_true", help="run host binaries directly (no qemu-arm)")
ap.add_argument("--bin", default="bin")
ap.add_argument("--port", type=int, default=18899)
args = ap.parse_args()
if not args.native and not args.rootfs:
    ap.error("--rootfs is required (or --native)")
QEMU = [] if args.native else ["qemu-arm", "-L", args.rootfs]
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
# 1.6.2: a parameter without '=' crashed the daemon (before the token check)
for m_, u_, b_, want_ in (("GET", "/api/status?x", None, 200), ("GET", "/api/status?x&y=1&z", None, 200),
                          ("POST", "/api/config", "persist", 400), ("POST", "/api/config", "exp_max_us", 400)):
    try:
        s = http(m_, u_, b_)[0]
    except OSError as e:
        s = "no answer: %s" % e
    check(s == want_ and p.poll() is None, "%s %s%s: parameter without '=' -> %d, daemon alive (%s)" % (m_, u_, " '%s'" % b_ if b_ else "", want_, s))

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

print("== 6. 1.2.0: long exposure, manual exposure, ISP modules (NR / DPC / sharpen)")
M6 = os.path.join(W, "mock6.state")
E6 = {"AETUNER_MOCK_STATE": M6}
conf = write_conf("v12.conf", ae_mode="slowshutter", slow_exp_max_us=2000000, antiflicker_en=0, mock_revert_s=2,
                  isp_watch_interval_ms=500)
p, logf = start("aetuner-mock", conf, env=E6)
st = http("GET", "/api/status")[1]
check(st["range_max_us"] == 1939994 and "clamped to 1939994 us (65533 lines" in st["target"]["note"],
      "slow_exp_max_us 2000000 clamped to the sensor limit 65533 lines = %d us" % st["range_max_us"])
check(st.get("sensor_max_exp_us") == 1939994, "status: sensor_max_exp_us")
check(http("POST", "/api/config", "slow_exp_max_us=2000001&persist=0")[0] == 400, "slow_exp_max_us above 2000000 rejected")
check(http("POST", "/api/config", "me_again=500&persist=0")[0] == 400, "me_again below 1024 rejected")
s_, r_ = http("POST", "/api/config", "sharpen_texture=auto&sharpen_edge=10&persist=0")[:2]
check(s_ == 400 and "sharpen" in r_["error"], "sharpen_texture=auto mixed with a number rejected")

s_, r_ = http("POST", "/api/config", "exp_op=manual&me_exp_us=1500000&me_again=31744&persist=0")[:2]
check(s_ == 200 and r_["applied"], "manual exposure 1.5 s / again 31744 applied")
st = wait_for(lambda: (lambda d: d if d.get("manual_ok") == 1 else None)(http("GET", "/api/status")[1]), 10)
check(st is not None and abs(st["exp_time_us"] - 1500000) < 100 and st["again"] == 31744 and st["op_type"] == "manual",
      "manual_ok=1: Query %s us, again %s" % (st and st["exp_time_us"], st and st["again"]))
check(st is not None and st["fps"] < 1.0, "slow shutter frame extended (%.2f fps)" % (st["fps"] if st else 0))
time.sleep(2.5)    # robcat revert (SetDayParam) in between: manual fields untouched by robcat, route re-applied
st = http("GET", "/api/status")[1]
check(st["op_type"] == "manual" and st["manual"]["exp_us"] == 1500000, "manual still active after a robcat revert")
# 1.6.1 (SLOW_SHUTTER.md): the mock froze E at the switch; E / slow_gain_threshold 32768 alone is far
# below one frame, so the 1.5 s above needed the exp_min override.  Change the time without leaving manual:
e = http("GET", "/api/effective")[1]["effective"]
check(e["exp_min_us"] == 1500000 and e["slow_gain_threshold"] == st["target"]["sysgain_max"],
      "slow manual override live: exp_min_us %s, threshold %s" % (e["exp_min_us"], e["slow_gain_threshold"]))
s_, r_ = http("POST", "/api/config", "me_exp_us=500000&persist=0")[:2]
st = wait_for(lambda: (lambda d: d if d.get("manual_ok") == 1 and abs(d["exp_time_us"] - 500000) < 100 else None)(http("GET", "/api/status")[1]), 10)
check(st is not None and 1.9 < st["fps"] < 2.1, "me_exp_us 1.5 s -> 0.5 s while manual: shutter follows (%s us, %.2f fps)"
      % (st and st["exp_time_us"], st["fps"] if st else 0))
s_, r_ = http("POST", "/api/config", "me_exp_us=20000&persist=0")[:2]
st = wait_for(lambda: (lambda d: d if d.get("manual_ok") == 1 and abs(d["exp_time_us"] - 20000) < 100 else None)(http("GET", "/api/status")[1]), 10)
check(st is not None and st["fps"] == 25.0, "20 ms manual in slow shutter: 25 fps, the frame is not stretched (%.2f fps)" % (st["fps"] if st else 0))
s_, r_ = http("POST", "/api/config", "exp_op=auto&me_exp_us=keep&me_again=keep&persist=0")[:2]
e = http("GET", "/api/effective")[1]["effective"]
check(s_ == 200 and r_["applied"] and e["exp_op"] == "auto" and e["exp_min_us"] == 30 and e["slow_gain_threshold"] == 32768,
      "exp_op=auto: exp_min back to robcat's 30 us, threshold back to slow_gain_threshold (%s, %s)" % (e["exp_min_us"], e["slow_gain_threshold"]))
s_, r_ = http("POST", "/api/config", "exp_op=manual&me_exp_us=1500000&me_again=31744&persist=0")[:2]
st = wait_for(lambda: (lambda d: d if d.get("manual_ok") == 1 and abs(d["exp_time_us"] - 1500000) < 100 else None)(http("GET", "/api/status")[1]), 10)
check(st is not None, "back to manual 1.5 s: reached again")
s_, r_ = http("POST", "/api/config", "ae_mode=fixfps&me_exp_us=100000&persist=0")[:2]
check(s_ == 200 and "fixfps: the sensor cannot expose longer than one frame" in r_["target"]["note"], "fixfps + 100 ms manual: note")
st = wait_for(lambda: (lambda d: d if d.get("manual_ok") == 0 else None)(http("GET", "/api/status")[1]), 10)
check(st is not None and "fixfps" in st["manual_msg"] and st["exp_time_us"] < 40000,
      "manual_ok=0 in fixfps: %s" % (st and st["manual_msg"]))
s_, r_ = http("POST", "/api/config", "exp_op=auto&ae_mode=slowshutter&me_exp_us=keep&me_again=keep&persist=0")[:2]
st = http("GET", "/api/status")[1]
check(s_ == 200 and st["op_type"] == "auto", "exp_op=auto: back to AE")

s_, r_ = http("POST", "/api/config", "nr_thresh=8&dpc_dynamic=0&sharpen_texture=20&sharpen_edge=30&bayer_sharpen_enable=0&persist=0")[:2]
check(s_ == 200 and r_["target"]["isp"]["mask"] != 0, "ISP targets accepted: " + json.dumps(r_["target"]["isp"]))
isp = http("GET", "/api/isp")[1]
check(isp["nr"]["enOpType"] == 1 and isp["nr"]["stManual"]["u8Thresh"] == 8, "NR manual, thresh 8")
check(isp["dp"]["stDynamicAttr"]["bEnable"] == 0 and isp["dp"]["stStaticAttr"]["u16BrightCount"] == 3,
      "dynamic DPC off, static DPC table untouched")
check(isp["yuv_sharpen"]["enOpType"] == 1 and isp["yuv_sharpen"]["stManual"]["u8TextureSt"] == 20 and
      isp["yuv_sharpen"]["stManual"]["u8EdgeSt"] == 30, "YUV sharpen manual 20/30")
check(isp["bayer_sharpen"]["bEnable"] == 0, "Bayer sharpen off")
st = wait_for(lambda: (lambda d: d if d["isp"]["dp"]["overwrites"] >= 1 else None)(http("GET", "/api/status")[1]), 8)
check(st is not None and st["isp"]["dp"]["live"]["dpc_dynamic"] == 0 or
      wait_for(lambda: http("GET", "/api/status")[1]["isp"]["dp"]["live"]["dpc_dynamic"] == 0, 3),
      "robcat's SetDayParam re-enabled dynamic DPC -> re-applied")
check(st is not None and st["isp"]["baseline"].get("dpc_dynamic") == 1 and st["isp"]["baseline"].get("nr_thresh") == 40,
      "ISP restore baseline = robcat's values")
stop(p)
log = open(logf).read()
check("restored robcat values (exit)" in log and "isp=0x" in log, "exit: ISP modules restored")
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock6"), "--once", "--dry-run",
               "--set", "nr_thresh=auto", "--set", "dpc_dynamic=1", "--set", "sharpen_texture=keep", "--set", "sharpen_edge=keep",
               "--set", "bayer_sharpen_enable=1"], env=E6)
check(rc == 0 and "DRY-RUN HI_MPI_ISP_Set" not in out,
      "after exit the shared mock ISP has robcat's NR / DPC / Bayer sharpen values again")

# P0-3 for the ISP: an earlier run left dpc_dynamic=0 in the ISP; the state file knows robcat's 1
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock6"), "--once",
               "--set", "dpc_dynamic=0", "--set", "mock_revert_s=0"], env=E6)
check(rc == 0 and "RESULT: OK" in out, "--once dpc_dynamic=0")
p, logf = start("aetuner-mock", conf, "--set", "dpc_dynamic=0", "--set", "mock_revert_s=0", env=E6)
st = http("GET", "/api/status")[1]
log = open(logf).read()
check(st["isp"]["baseline"].get("dpc_dynamic") == 1 and "baseline corrected from state: dpc_dynamic 0->1" in log,
      "polluted live dpc_dynamic=0 corrected to robcat's 1 from the state file")
stop(p)

# fault injection: one module with a larger device struct, one without MPI
rc, out = run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock6"), "--once",
               "--set", "mock_revert_s=0", "--set", "nr_thresh=9", "--set", "sharpen_texture=11", "--set", "dpc_dynamic=0"],
              env={"AETUNER_MOCK_ISP_ABI": "yuv_sharpen", "AETUNER_MOCK_ISP_NOSYS": "dp"})
check(rc == 1 and "RESULT: PARTIAL" in out and "yuv_sharpen not applied" in out and "wrote past 384 bytes" in out and
      "dp not applied" in out and "nr not applied" not in out,
      "guarded Get: oversized struct and missing MPI disable only their module (exit 1, PARTIAL)")

print("== 7. 1.3.0: sensor HCG (IMX385 0x3009 bit 4, emulated I2C register in the mock)")
import math, struct
# the mock's shared state file ends with: 0x3009 (u32), GPIO7 DATA (u32), VPSS group 0 VPSS_GRP_ATTR_S (96 bytes),
# 1.6.1: the AE's E frozen at auto -> manual (double)
MOCK_TAIL = 4 + 4 + 96
MOCK_TAIL_AFTER = 8
def mock_tail(path):
    with open(path, "rb") as f:
        return f.read()[-(MOCK_TAIL + MOCK_TAIL_AFTER):-MOCK_TAIL_AFTER]
def sns_reg(path):
    return struct.unpack("<I", mock_tail(path)[0:4])[0]
def gpio7(path):
    return struct.unpack("<I", mock_tail(path)[4:8])[0]
def vpss_attr(path):          # 24 u32 words
    return list(struct.unpack("<24I", mock_tail(path)[8:]))
def nr_en(path):              # bNrEn = word 5 (byte 20)
    return vpss_attr(path)[5]
M7 = os.path.join(W, "mock7.state")
E7 = {"AETUNER_MOCK_STATE": M7}
conf = write_conf("hcg.conf", mock_revert_s=0)
p, logf = start("aetuner-mock", conf, env=E7)
st = http("GET", "/api/status")[1]
h = st["hcg"]
check(h["mode"] == "keep" and h["avail"] == -1 and h["reads"] == 0 and h["wanted"] == -1,
      "hcg=keep (default): no I2C access at all (avail -1, reads 0)")
sg0 = st["sysgain"]
s, r, _ = http("POST", "/api/config", "hcg=1&persist=0")
check(s == 200 and r["hcg_applied"] and r["hcg"]["reg"] == 0x12 and r["hcg"]["sets"] == 1 and r["hcg"]["set_by_aetuner"] == 1,
      "POST hcg=1: 0x3009 0x02 -> 0x12, read back (sets 1, reads %d)" % r["hcg"]["reads"])
check(sns_reg(M7) == 0x12, "mock sensor register is 0x12")
check("sns.hcg_on=1" in open(os.path.join(W, "hcg.conf.state")).read(), "state file records that aetuner switched HCG on")
st = wait_for(lambda: (lambda x: x if x["sysgain"] < sg0 * 0.75 else None)(http("GET", "/api/status")[1]), 5)
check(st is not None, "mock AE: HCG halves the gain the scene needs (sysgain %d -> %s)" % (sg0, st and st["sysgain"]))
s, r, _ = http("GET", "/api/hcg")
check(s == 200 and r["ok"] and r["hcg"]["reg_hex"] == "0x12" and r["hcg"]["on"] == 1, "GET /api/hcg: fresh read 0x12")
s, r, _ = http("POST", "/api/hcg", "on=1")
check(s == 405, "POST /api/hcg refused (switch with /api/config)")
s, r, _ = http("POST", "/api/config", "hcg=1&persist=0")
check(s == 200 and r["hcg"]["sets"] == 1, "hcg=1 again: already 0x12, no second write")
s, r, _ = http("POST", "/api/config", "hcg=keep&persist=0")
check(s == 200 and r["hcg"]["reg"] == 0x02 and r["hcg"]["set_by_aetuner"] == 0 and sns_reg(M7) == 0x02,
      "hcg=keep: what aetuner switched on is switched back to 0x02")
http("POST", "/api/config", "hcg=1&persist=0")
s, r, _ = http("POST", "/api/enable", "on=0")
check(s == 200 and sns_reg(M7) == 0x02, "POST /api/enable on=0 restores LCG")
s, r, _ = http("POST", "/api/enable", "on=1")
check(s == 200 and r["ok"] and sns_reg(M7) == 0x12, "POST /api/enable on=1 switches HCG on again (hcg=1 in config)")
s, r, _ = http("POST", "/api/restore", "")
check(s == 200 and sns_reg(M7) == 0x02, "POST /api/restore restores LCG")
http("POST", "/api/enable", "on=1")
check(sns_reg(M7) == 0x12, "HCG on before SIGTERM")
rc = stop(p)
log = open(logf).read()
check(rc == 0 and sns_reg(M7) == 0x02 and "HCG off (exit)" in log, "SIGTERM: restore_on_exit switches back to LCG")
check("sns.hcg_on" not in open(os.path.join(W, "hcg.conf.state")).read(), "state file: HCG flag cleared after the restore")

# kill -9 while on, restart with hcg=keep: the state file says it was aetuner's
p, logf = start("aetuner-mock", conf, "--set", "hcg=1", env=E7)
check(sns_reg(M7) == 0x12, "daemon started with hcg=1: register 0x12")
stop(p, signal.SIGKILL)
check(sns_reg(M7) == 0x12, "kill -9 leaves 0x12")
p, logf = start("aetuner-mock", conf, env=E7)
st = http("GET", "/api/status")[1]
log = open(logf).read()
check(sns_reg(M7) == 0x02 and "still on from an earlier aetuner run" in log and st["hcg"]["set_by_aetuner"] == 0,
      "restart with hcg=keep: earlier HCG switched back from the state file")
stop(p)

# hcg_check_s: a sensor re-init (robcat restart) is found and re-written
p, logf = start("aetuner-mock", conf, "--set", "hcg=1", "--set", "hcg_check_s=1", env=dict(E7, AETUNER_MOCK_SNS_REINIT_S="2"))
st = wait_for(lambda: (lambda x: x if x["hcg"]["overwrites"] >= 1 and x["hcg"]["reg"] == 0x12 else None)(http("GET", "/api/status")[1]), 8)
check(st is not None and "behind aetuner's back" in open(logf).read(),
      "hcg_check_s=1: sensor re-init found and HCG written again (overwrites %s)" % (st and st["hcg"]["overwrites"]))
stop(p)
check(sns_reg(M7) == 0x02, "and restored on exit")

# --once / --once --restore / --dry-run
mk7 = lambda *a, env=None: run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock7"), "--once"] + list(a),
                               env=dict(E7, **(env or {})))
rc, out = mk7("--dry-run", "--set", "hcg=1")
check(rc == 0 and "DRY-RUN sensor 0x3009: 0x02 -> 0x12" in out and sns_reg(M7) == 0x02, "--once --dry-run hcg=1: printed, not written")
rc, out = mk7("--set", "hcg=1")
check(rc == 0 and "HCG: on, 0x3009 = 0x12 (read back)" in out and sns_reg(M7) == 0x12, "--once hcg=1: on, left on after exit")
rc, out = mk7("--restore")
check(rc == 0 and "HCG: switched back to LCG" in out and sns_reg(M7) == 0x02, "--once --restore: HCG back to LCG from the state file")

# faults only disable the HCG switch; the AE part is still applied
E7b = {"AETUNER_MOCK_STATE": ""}
rc, out = mk7("--set", "hcg=1", "--set", "state_file=" + os.path.join(W, "h1.state"), env=dict(E7b, AETUNER_MOCK_SNS_REG="0x01"))
check(rc == 1 and "RESULT: PARTIAL" in out and "reads 0x01, expected 0x02 or 0x12" in out and "DRY-RUN" not in out,
      "unexpected 0x3009 value (0x01): never written, PARTIAL, exit 1")
rc, out = mk7("--set", "hcg=1", "--set", "state_file=" + os.path.join(W, "h2.state"), env=dict(E7b, AETUNER_MOCK_SNS_FAIL="write"))
check(rc == 1 and "RESULT: PARTIAL" in out and "I2C write of 0x3009 failed" in out, "I2C write error: PARTIAL, exit 1")
rc, out = mk7("--set", "hcg=1", "--set", "state_file=" + os.path.join(W, "h3.state"), env=dict(E7b, AETUNER_MOCK_SNS_STUCK="1"))
check(rc == 1 and "reads 0x02 after writing 0x12" in out, "write not taken: read-back mismatch reported")
p, logf = start("aetuner-mock", conf, "--set", "state_file=" + os.path.join(W, "h4.state"), env=dict(E7b, AETUNER_MOCK_SNS_FAIL="read"))
for i in range(3):
    s, r, _ = http("POST", "/api/config", "hcg=1&persist=0")
st = http("GET", "/api/status")[1]
check(st["hcg"]["avail"] == 0 and "I2C read" in st["hcg"]["error"] and st["enforcing"] == 1 and st["range_max_us"] == 30060,
      "3 I2C errors disable only the HCG switch (AE still enforced)")
s, r, _ = http("GET", "/api/hcg")
check(s == 503 and not r["ok"], "GET /api/hcg while disabled: 503")
stop(p)

print("== 8. 1.4.0: GET /api/effective (actual values per config key) and the web page")
E8 = {"AETUNER_MOCK_STATE": os.path.join(W, "mock8.state")}
conf = write_conf("eff.conf", mock_revert_s=0)
p, logf = start("aetuner-mock", conf, env=E8)
s, r, _ = http("GET", "/api/effective")
cfgkeys = set(http("GET", "/api/config")[1]["config"])
check(s == 200 and r["ok"] and set(r["effective"]) == cfgkeys - {"http_token"},
      "GET /api/effective: one entry per config key (http_token never shown)")
e = r["effective"]
check(e["enable"] == 1 and e["exp_max_us"] == 30060 and e["slow_exp_max_us"] is None and e["ae_mode"] == "fixfps"
      and e["again_max"] == 31744 and e["antiflicker_en"] == 1, "AE values read back in config units (exp_max 40000 -> 30060 in effect)")
check(e["route_mode"] is None and e["route"].count(";") == 4 and r["route_ex_valid"] == 1, "route: RouteEx in effect as t:ag:dg:idg;... (5 nodes)")
check(e["exp_op"] == "auto" and e["me_exp_us"] == "auto" and e["nr_thresh"] == "auto" and e["dpc_dynamic"] == 1,
      "keep keys show robcat's values (manual exposure auto, NR auto, DPC on)")
check(e["hcg"] is None and "I2C not accessed" in r["source"]["hcg"] and http("GET", "/api/status")[1]["hcg"]["reads"] == 0,
      "hcg=keep: /api/effective does not touch I2C")
check(r["restart_pending"] == [] and e["http_port"] == args.port and e["watch_interval_ms"] == 300, "daemon keys: running values")
s, r, _ = http("POST", "/api/config", "ae_mode=slowshutter&slow_exp_max_us=200000&antiflicker_en=0&exp_op=manual&me_exp_us=100000"
               "&me_again=auto&nr_thresh=8&sharpen_texture=0&sharpen_edge=0&hcg=1&persist=0")
check(s == 200 and r["applied"], "POST slow shutter + manual exposure + NR/sharpen + HCG")
e2 = http("GET", "/api/effective")[1]
e = e2["effective"]
check(e["ae_mode"] == "slowshutter" and e["exp_max_us"] is None and e["slow_exp_max_us"] == r["target"]["exp_max_us"]
      and e["antiflicker_en"] == 0,
      "slowshutter: limit reported under slow_exp_max_us (%s), exp_max_us null" % e["slow_exp_max_us"])
check(e["slow_gain_threshold"] == r["target"]["gain_threshold"] == r["target"]["sysgain_max"] and e["exp_min_us"] == 100000,
      "slow shutter manual 100 ms: live threshold = SysGain max %s, exp_min_us = me_exp_us (%s)" % (e["slow_gain_threshold"], e["exp_min_us"]))
check(e["exp_op"] == "manual" and e["me_exp_us"] == 100000 and e["me_again"] == "auto", "manual exposure read back (100000 us, again auto)")
check(e["nr_thresh"] == 8 and e["sharpen_texture"] == 0 and e["sharpen_edge"] == 0, "ISP modules read back (nr_thresh 8, sharpen 0/0)")
check(e["hcg"] == 1 and e2["source"]["hcg"] == "ok", "hcg=1: fresh 0x3009 read, HCG on")
s, r, _ = http("POST", "/api/config", "http_port=%d&persist=0" % (args.port + 7))
e2 = http("GET", "/api/effective")[1]
check(s == 200 and r["restart_required"] == ["http_port"] and e2["restart_pending"] == ["http_port"] and e2["effective"]["http_port"] == args.port,
      "http_port change: still running on %d, listed in restart_pending" % args.port)
s, r, _ = http("POST", "/api/effective", "x=1")
check(s == 405, "POST /api/effective refused")
s, h, _ = http("GET", "/")
check(s == 200 and "/api/effective" in h and "应用并保存" in h, "web page uses /api/effective")
stop(p)

print("== 9. 1.5.0: IR-CUT (GPIO7_7, emulated GPIO7 in the mock)")
M9 = os.path.join(W, "mock9.state")
E9 = {"AETUNER_MOCK_STATE": M9}
conf = write_conf("ircut.conf", mock_revert_s=0)
p, logf = start("aetuner-mock", conf, env=E9)
st = http("GET", "/api/status")[1]
ic = st["ircut"]
check(ic["mode"] == "keep" and ic["wanted"] == -1 and ic["sets"] == 0 and ic["avail"] == 1 and ic["night"] == 0
      and ic["data_hex"] == "0x80" and ic["dir_hex"] == "0x80", "ircut=keep (default): status reads the pin (day, 0x80), never writes")
r0 = ic["reads"]
st = http("GET", "/api/status")[1]
check(st["ircut"]["reads"] == r0 + 1, "one GPIO read per status request, no other reads")
s, r, _ = http("POST", "/api/config", "ircut=night&persist=0")
check(s == 200 and r["ircut_applied"] and r["ircut"]["night"] == 1 and r["ircut"]["sets"] == 1 and r["ircut"]["set_by_aetuner"] == 1
      and r["ircut"]["reads"] == r0 + 1, "POST ircut=night: one masked write, no read-back")
check(gpio7(M9) == 0x00, "mock GPIO7 bit 7 = 0 (filter out)")
check("gpio.ircut_night=1" in open(os.path.join(W, "ircut.conf.state")).read(), "state file records that aetuner switched to night")
s, r, _ = http("POST", "/api/config", "ircut=night&persist=0")
check(s == 200 and r["ircut"]["sets"] == 1, "ircut=night again: already night, no second write")
s, r, _ = http("GET", "/api/ircut")
check(s == 200 and r["ok"] and r["ircut"]["night"] == 1 and r["ircut"]["data_hex"] == "0x00", "GET /api/ircut: reads 0x00 (night)")
s, r, _ = http("POST", "/api/ircut", "night=1")
check(s == 405, "POST /api/ircut refused (switch with /api/config)")
e = http("GET", "/api/effective")[1]
check(e["effective"]["ircut"] == "night" and e["source"]["ircut"] == "ok", "GET /api/effective: ircut = night")
s, r, _ = http("POST", "/api/config", "ircut=keep&persist=0")
check(s == 200 and r["ircut"]["night"] == 0 and r["ircut"]["set_by_aetuner"] == 0 and gpio7(M9) == 0x80,
      "ircut=keep: the night aetuner set is switched back to day")
s, r, _ = http("POST", "/api/config", "ircut=day&persist=0")
check(s == 200 and r["ircut"]["sets"] == 2, "ircut=day while day: no write")
http("POST", "/api/config", "ircut=night&persist=0")
s, r, _ = http("POST", "/api/enable", "on=0")
check(s == 200 and gpio7(M9) == 0x80, "POST /api/enable on=0 switches back to day")
s, r, _ = http("POST", "/api/enable", "on=1")
check(s == 200 and r["ok"] and gpio7(M9) == 0x00, "POST /api/enable on=1 switches to night again (ircut=night in config)")
s, r, _ = http("POST", "/api/restore", "")
check(s == 200 and gpio7(M9) == 0x80, "POST /api/restore switches back to day")
http("POST", "/api/enable", "on=1")
check(gpio7(M9) == 0x00, "night before SIGTERM")
rc = stop(p)
log = open(logf).read()
check(rc == 0 and gpio7(M9) == 0x80 and "IR-CUT day, filter in (exit)" in log, "SIGTERM: restore_on_exit switches back to day")
check("gpio.ircut_night" not in open(os.path.join(W, "ircut.conf.state")).read(), "state file: night flag cleared after the restore")

# kill -9 at night, restart with ircut=keep: the state file says it was aetuner's
p, logf = start("aetuner-mock", conf, "--set", "ircut=night", env=E9)
check(gpio7(M9) == 0x00, "daemon started with ircut=night: pin 0")
stop(p, signal.SIGKILL)
p, logf = start("aetuner-mock", conf, env=E9)
st = http("GET", "/api/status")[1]
log = open(logf).read()
check(gpio7(M9) == 0x80 and "still night from an earlier aetuner run" in log and st["ircut"]["set_by_aetuner"] == 0,
      "restart with ircut=keep: earlier night switched back from the state file")
stop(p)

mk9 = lambda *a, env=None: run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock9"), "--once"] + list(a),
                               env=dict(E9, **(env or {})))
rc, out = mk9("--dry-run", "--set", "ircut=night")
check(rc == 0 and "DRY-RUN IR-CUT GPIO7_7: 1 -> 0 (night)" in out and gpio7(M9) == 0x80, "--once --dry-run ircut=night: printed, not written")
rc, out = mk9("--set", "ircut=night")
check(rc == 0 and "IR-CUT: night, GPIO7_7 = 0" in out and gpio7(M9) == 0x00, "--once ircut=night: night, left at night after exit")
rc, out = mk9("--restore")
check(rc == 0 and "IR-CUT: switched back to day" in out and gpio7(M9) == 0x80, "--once --restore: back to day from the state file")

# faults only disable the IR-CUT switch; the AE part is still applied
E9b = {"AETUNER_MOCK_STATE": ""}
rc, out = mk9("--set", "ircut=night", "--set", "state_file=" + os.path.join(W, "i1.state"), env=dict(E9b, AETUNER_MOCK_IRCUT_DIR="0x00"))
check(rc == 1 and "RESULT: PARTIAL" in out and "GPIO7_7 is not an output" in out, "GPIO7_7 not an output: never written, PARTIAL, exit 1")
p, logf = start("aetuner-mock", conf, "--set", "state_file=" + os.path.join(W, "i2.state"), env=dict(E9b, AETUNER_MOCK_IRCUT_FAIL="1"))
s, r, _ = http("POST", "/api/config", "ircut=night&persist=0")
st = http("GET", "/api/status")[1]
check(s == 200 and not r["ircut_applied"] and st["ircut"]["avail"] == 0 and "/dev/mem" in st["ircut"]["error"] and st["enforcing"] == 1
      and st["range_max_us"] == 30060, "no /dev/mem: only the IR-CUT switch is disabled (AE still enforced)")
s, r, _ = http("GET", "/api/ircut")
check(s == 503 and not r["ok"], "GET /api/ircut while disabled: 503")
s, h, _ = http("GET", "/")
check(s == 200 and "IR-CUT" in h and "ircutst" in h, "web page has the IR-CUT card")
stop(p)

print("== 10. 1.6.0: VPSS 3DNR (group 0 bNrEn, emulated /dev/vpss in the mock)")
M10 = os.path.join(W, "mock10.state")
E10 = {"AETUNER_MOCK_STATE": M10}
conf = write_conf("nr3d.conf", mock_revert_s=0)
p, logf = start("aetuner-mock", conf, env=E10)
st = http("GET", "/api/status")[1]
n3 = st["nr3d"]
check(n3["mode"] == "keep" and n3["wanted"] == -1 and n3["sets"] == 0 and n3["avail"] == 1 and n3["on"] == 1 and n3["grp"] == 0
      and n3["max_w"] == 1920 and n3["max_h"] == 1080 and n3["ref_frames"] == 2 and n3["check_s"] == 5,
      "nr3d=keep (default): status reads group 0 (1920x1080, bNrEn 1, 2 ref frames), never writes")
r0 = n3["reads"]
st = http("GET", "/api/status")[1]
check(st["nr3d"]["reads"] == r0 + 1, "one GetGrpAttr per status request")
before = vpss_attr(M10)
s, r, _ = http("POST", "/api/config", "nr3d=off&persist=0")
after = vpss_attr(M10)
check(s == 200 and r["nr3d_applied"] and r["nr3d"]["on"] == 0 and r["nr3d"]["state"] == 0 and r["nr3d"]["sets"] == 1
      and r["nr3d"]["set_by_aetuner"] == 1, "POST nr3d=off: one SetGrpAttr, read back")
check(after[5] == 0 and before[5] == 1 and after[:5] + after[6:] == before[:5] + before[6:], "only bNrEn (word 5) changed in the group attributes")
check("vpss.nr3d_off=1" in open(os.path.join(W, "nr3d.conf.state")).read(), "state file records that aetuner switched 3DNR off")
log = open(logf).read()
check("3DNR off (api config): VPSS group 0 bNrEn 1 -> 0, read back ok" in log, "log: 3DNR off, read back ok")
s, r, _ = http("POST", "/api/config", "nr3d=off&persist=0")
check(s == 200 and r["nr3d"]["sets"] == 1, "nr3d=off again: already off, no second write")
s, r, _ = http("GET", "/api/nr3d")
check(s == 200 and r["ok"] and r["nr3d"]["on"] == 0 and len(r["attr"]) == 24 and r["attr"][5] == 0 and r["attr"][0] == 1920,
      "GET /api/nr3d: bNrEn 0 and the 24 words of VPSS_GRP_ATTR_S")
s, r, _ = http("POST", "/api/nr3d", "on=1")
check(s == 405, "POST /api/nr3d refused (switch with /api/config)")
e = http("GET", "/api/effective")[1]
check(e["effective"]["nr3d"] == "off" and e["source"]["nr3d"] == "ok" and e["effective"]["nr3d_check_s"] == 5,
      "GET /api/effective: nr3d = off, nr3d_check_s = 5")
s, r, _ = http("POST", "/api/config", "nr3d=keep&persist=0")
check(s == 200 and r["nr3d"]["on"] == 1 and r["nr3d"]["set_by_aetuner"] == 0 and nr_en(M10) == 1,
      "nr3d=keep: the 3DNR aetuner switched off is switched back on")
s, r, _ = http("POST", "/api/config", "nr3d=on&persist=0")
check(s == 200 and r["nr3d"]["sets"] == 2, "nr3d=on while on: no write")
http("POST", "/api/config", "nr3d=off&persist=0")
s, r, _ = http("POST", "/api/enable", "on=0")
check(s == 200 and r["ok"] and nr_en(M10) == 1, "POST /api/enable on=0 switches 3DNR back on")
s, r, _ = http("POST", "/api/enable", "on=1")
check(s == 200 and r["ok"] and nr_en(M10) == 0, "POST /api/enable on=1 switches it off again (nr3d=off in config)")
s, r, _ = http("POST", "/api/restore", "")
check(s == 200 and r["ok"] and nr_en(M10) == 1, "POST /api/restore switches 3DNR back on")
http("POST", "/api/enable", "on=1")
check(nr_en(M10) == 0, "off before SIGTERM")
rc = stop(p)
log = open(logf).read()
check(rc == 0 and nr_en(M10) == 1 and "3DNR on (exit)" in log and "3DNR writes: " in log, "SIGTERM: restore_on_exit switches 3DNR back on")
check("vpss.nr3d_off" not in open(os.path.join(W, "nr3d.conf.state")).read(), "state file: off flag cleared after the restore")

# robcat re-creates the group (NR back on): nr3d_check_s finds it and writes again
p, logf = start("aetuner-mock", conf, "--set", "nr3d=off", "--set", "nr3d_check_s=1", env=dict(E10, AETUNER_MOCK_NR3D_RECREATE_S="2"))
ow = wait_for(lambda: http("GET", "/api/status")[1]["nr3d"]["overwrites"] >= 1, 12)
time.sleep(1.5)
st = http("GET", "/api/status")[1]
log = open(logf).read()
check(ow and st["nr3d"]["on"] == 0 and "behind aetuner's back" in log and "re-created VPSS group 0" in log,
      "nr3d_check_s=1: re-created group (bNrEn 1) found and switched off again")
stop(p)
check(nr_en(M10) == 1, "and switched back on at exit")

# kill -9 while off, restart with nr3d=keep: the state file says it was aetuner's
p, logf = start("aetuner-mock", conf, "--set", "nr3d=off", env=E10)
check(nr_en(M10) == 0, "daemon started with nr3d=off: bNrEn 0")
stop(p, signal.SIGKILL)
check(nr_en(M10) == 0, "kill -9 leaves 3DNR off")
p, logf = start("aetuner-mock", conf, env=E10)
st = http("GET", "/api/status")[1]
log = open(logf).read()
check(nr_en(M10) == 1 and "still off from an earlier aetuner run" in log and st["nr3d"]["set_by_aetuner"] == 0,
      "restart with nr3d=keep: earlier off switched back on from the state file")
stop(p)

mk10 = lambda *a, env=None: run([os.path.join(BIN, "aetuner-mock"), "-c", conf, "--lock", os.path.join(W, "lock10"), "--once"] + list(a),
                                env=dict(E10, **(env or {})))
rc, out = mk10("--dry-run", "--set", "nr3d=off")
check(rc == 0 and "DRY-RUN VPSS group 0 bNrEn: 1 -> 0 (3DNR off)" in out and nr_en(M10) == 1, "--once --dry-run nr3d=off: printed, not written")
rc, out = mk10("--set", "nr3d=off")
check(rc == 0 and "3DNR: off, VPSS group 0 bNrEn = 0 (read back)" in out and nr_en(M10) == 0, "--once nr3d=off: off, left off after exit")
rc, out = mk10("--restore")
check(rc == 0 and "3DNR: switched back on" in out and nr_en(M10) == 1, "--once --restore: 3DNR back on from the state file")

# faults only disable the 3DNR switch; the AE part is still applied
E10b = {"AETUNER_MOCK_STATE": ""}
rc, out = mk10("--set", "nr3d=off", "--set", "state_file=" + os.path.join(W, "n1.state"), env=dict(E10b, AETUNER_MOCK_NR3D_FAIL="set"))
check(rc == 1 and "RESULT: PARTIAL" in out and "3DNR: not applied" in out and "NOT_PERM" in out, "SetGrpAttr refused: PARTIAL, exit 1, error named")
rc, out = mk10("--set", "nr3d=off", "--set", "state_file=" + os.path.join(W, "n2.state"), env=dict(E10b, AETUNER_MOCK_NR3D_LAYOUT="bad"))
check(rc == 1 and "RESULT: PARTIAL" in out and "does not look as expected" in out, "unexpected VPSS_GRP_ATTR_S: switch disabled before any write")
rc, out = mk10("--set", "nr3d=off", "--set", "state_file=" + os.path.join(W, "n3.state"), env=dict(E10b, AETUNER_MOCK_NR3D_STUCK="1"))
check(rc == 1 and "RESULT: PARTIAL" in out and "differs at word 5" in out, "Set without effect: read-back mismatch reported")
p, logf = start("aetuner-mock", conf, "--set", "state_file=" + os.path.join(W, "n4.state"), env=dict(E10b, AETUNER_MOCK_NR3D_FAIL="open"))
s, r, _ = http("POST", "/api/config", "nr3d=off&persist=0")
st = http("GET", "/api/status")[1]
check(s == 200 and not r["nr3d_applied"] and st["nr3d"]["avail"] == 0 and "/dev/vpss" in st["nr3d"]["error"] and st["enforcing"] == 1
      and st["range_max_us"] == 30060, "no /dev/vpss: only the 3DNR switch is disabled (AE still enforced)")
s, r, _ = http("GET", "/api/nr3d")
check(s == 503 and not r["ok"], "GET /api/nr3d while disabled: 503")
e = http("GET", "/api/effective")[1]
check(e["effective"]["nr3d"] is None and "/dev/vpss" in e["source"]["nr3d"], "GET /api/effective: nr3d null with the reason")
s, h, _ = http("GET", "/")
check(s == 200 and "3D 降噪" in h and "nr3dst" in h, "web page has the 3DNR card")
stop(p)

if args.native:
    print("== 5. skipped (--native: needs the ARM binaries)")
else:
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
  rc, out = run([os.path.join(BIN, "aetuner"), "--backend", "mock", "-c", conf, "--lock", os.path.join(W, "lock3"), "--once",
                 "--set", "hcg=1", "--set", "state_file=" + os.path.join(W, "h5.state")], env={"AETUNER_MOCK_STATE": ""})
  check(rc == 0 and "HCG: on, 0x3009 = 0x12" in out, "aetuner --backend mock: HCG uses the emulated register")
  rc, out = run([os.path.join(BIN, "aetuner"), "--version"])
  check(rc == 0 and "mpi vreg mock" in out, "aetuner --version lists backends")

  print("== 5b. aegrab: loads with the device libmpi, argument checks (also serve), no device -> exit 2, nothing written")
  G = os.path.join(BIN, "aegrab")
  gst = os.path.join(W, "aegrab.state")
  rc, out = run([G, "--version"])
  check(rc == 0 and out.startswith("aegrab "), "aegrab --version (libmpi + audio libs resolved by ld-uClibc)")
  rc, out = run([G, "--help"])
  check(rc == 0 and "raw|yuv" in out and "--restore" in out, "aegrab --help")
  for bad in ([], ["raw"], ["-o", "x"], ["yuv", "-o", "x", "--vpss", "0:12"], ["raw", "-o", "x", "--skip", "-1"],
              ["raw", "-o", "x", "--timeout-ms", "5"], ["raw", "-o", "x", "--raw-chn", "23"], ["jpg", "-o", "x"]):
      rc, out = run([G] + bad)
      check(rc == 2, "aegrab %s -> usage, exit 2" % " ".join(bad))
  t0 = time.time()
  outf = os.path.join(W, "f.raw")
  rc, out = run([G, "raw", "-o", outf, "--state", gst], timeout=30)
  check(rc == 2 and "/dev/vi not accessible" in out and time.time() - t0 < 10, "aegrab raw without /dev/vi -> exit 2 quickly")
  check(not os.path.exists(gst) and not os.path.exists(outf), "aegrab raw failed before any change: no state file, no output")
  rc, out = run([G, "yuv", "-o", outf], timeout=30)
  check(rc == 2 and "/dev/vpss not accessible" in out, "aegrab yuv without /dev/vpss -> exit 2")
  rc, out = run([G, "--restore", "--state", gst], timeout=30)
  check(rc == 2, "aegrab --restore without /dev/vi -> exit 2")
  rc, out = run([G, "--help"])
  check(rc == 0 and "aegrab serve" in out and "/api/raw" in out and "/api/yuv" in out, "aegrab --help documents serve")
  for bad in (["serve", "-p", "0"], ["serve", "-p", "70000"], ["serve", "-o", "x"], ["serve", "raw"], ["serve", "--restore"],
              ["serve", "--skip", "-1"], ["serve", "--token", "x" * 100], ["raw", "-o", "x", "serve"]):
      rc, out = run([G] + bad)
      check(rc == 2, "aegrab %s -> usage, exit 2" % " ".join(bad[:4]))
  t0 = time.time()
  rc, out = run([G, "serve", "-p", "18898", "--bind", "127.0.0.1", "--state", gst], timeout=30)
  check(rc == 2 and "not accessible" in out and time.time() - t0 < 10, "aegrab serve without /dev/vi -> exit 2 quickly, no listener")
  check(not os.path.exists(gst), "aegrab serve failed before any change: no state file")

  print("== 5c. aegrab 1.2.0: dng --from (no device), DNG tags and pixels, lossless JPEG option")

  def tif_ifd(b, off):
      n = struct.unpack_from("<H", b, off)[0]
      tags = {}
      size = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1, 10: 8}
      for i in range(n):
          tag, typ, cnt, val = struct.unpack_from("<HHII", b, off + 2 + 12 * i)
          sz = size[typ] * cnt
          raw = b[off + 10 + 12 * i: off + 14 + 12 * i] if sz <= 4 else b[val:val + sz]
          if typ == 3:
              v = list(struct.unpack_from("<%dH" % cnt, raw))
          elif typ == 4:
              v = list(struct.unpack_from("<%dI" % cnt, raw))
          elif typ in (5, 10):
              f = "<%di" % (2 * cnt) if typ == 10 else "<%dI" % (2 * cnt)
              q = struct.unpack_from(f, raw)
              v = [q[2 * k] / q[2 * k + 1] for k in range(cnt)]
          else:
              v = bytes(raw[:sz])
          tags[tag] = v
      return tags

  rw, rh = 320, 260
  rawf, dngf, dngc = os.path.join(W, "in.raw"), os.path.join(W, "o.dng"), os.path.join(W, "oc.dng")
  px = [(240 + x * 3 + y * 5 + ((x ^ y) & 1) * 700) & 0xfff for y in range(rh) for x in range(rw)]
  with open(rawf, "wb") as f:
      f.write(struct.pack("<%dH" % len(px), *px))
  ispf = os.path.join(os.path.dirname(os.path.abspath(__file__)), "proc_umap_isp.txt")
  rc, out = run([G, "dng", "--from", rawf, "--size", "%dx%d" % (rw, rh), "-o", dngf, "--isp", ispf], timeout=60)
  check(rc == 0 and out.startswith("OK dng %dx%d uncompressed black=240 colour=isp" % (rw, rh)) and "iso=4786" in out,
        "aegrab dng --from --isp: OK line (%s)" % out.strip()[:120])
  b = open(dngf, "rb").read() if os.path.exists(dngf) else b"II*\0\0\0\0\0"
  t = tif_ifd(b, struct.unpack_from("<I", b, 4)[0]) if b[:4] == b"II*\0" and len(b) > 8 else {}
  check(t.get(256) == [rw] and t.get(257) == [rh] and t.get(259) == [1] and t.get(262) == [32803] and t.get(33422) == b"\0\1\1\2"
        and t.get(50706) == b"\1\4\0\0" and t.get(50714) == [240] and t.get(50717) == [4095] and t.get(50778) == [21],
        "dng: CFA RGGB, DNG 1.4, black 240, white 4095, D65 (ARM build)")
  ok = 273 in t and list(struct.unpack_from("<%dH" % len(px), b, t[273][0])) == px
  check(ok, "dng: strip = the raw file, bit exact")
  check(abs(t.get(50728, [0])[0] - 0x10f / 0x221) < 1e-5 and t.get(50721, [0, 0])[1] < 0, "dng: AsShotNeutral and ColorMatrix1 from the ISP file")
  rc, out = run([G, "dng", "--from", rawf, "--size", "%dx%d" % (rw, rh), "-o", dngc, "--compress", "--black", "200"], timeout=60)
  bc = open(dngc, "rb").read() if os.path.exists(dngc) else b""
  tc = tif_ifd(bc, struct.unpack_from("<I", bc, 4)[0]) if bc[:4] == b"II*\0" else {}
  check(rc == 0 and "lj92 black=200 colour=default" in out and tc.get(259) == [7] and tc.get(322) == [256] and len(tc.get(324, [])) == 4
        and tc.get(50714) == [200] and len(bc) < len(b) and all(bc[o:o + 4] == b"\xff\xd8\xff\xc3" for o in tc.get(324, [])),
        "dng --compress --black 200: 2x2 lossless JPEG tiles, smaller (%d < %d bytes)" % (len(bc), len(b)))
  rc, out = run([G, "dng", "--from", rawf, "-o", dngf], timeout=30)
  check(rc == 1 and "needs" in out, "dng --from with the wrong size -> exit 1")
  rc, out = run([G, "dng", "--from", os.path.join(W, "nope.raw"), "-o", dngf], timeout=30)
  check(rc == 1 and "cannot read" in out, "dng --from a missing file -> exit 1")
  for bad in (["raw", "--from", rawf, "-o", "x"], ["dng", "-o", "x", "--size", "3x2"], ["dng", "-o", "x", "--black", "4095"],
              ["serve", "--from", rawf], ["raw", "-o", "x", "--compress"], ["yuv", "-o", "x", "--black", "100"]):
      rc, out = run([G] + bad)
      check(rc == 2, "aegrab %s -> exit 2" % " ".join(bad[:3]))
  rc, out = run([G, "dng", "-o", os.path.join(W, "g.dng"), "--state", gst], timeout=30)
  check(rc == 2 and "/dev/vi not accessible" in out and not os.path.exists(gst), "aegrab dng (grab) without /dev/vi -> exit 2, no state file")
  rc, out = run([G, "--help"])
  check(rc == 0 and "/api/dng" in out and "--compress" in out, "aegrab --help documents dng")

  print("== 5d. aegrab 1.3.0: jpeg --from (no device; libjpeg-turbo with Neon, static), JPEG markers and pixels")

  def jpeg_info(b):
      """SOI .. EOI, JFIF APP0, SOF0 -> (width, height, [(id, hv, tq)]) or None"""
      if len(b) < 4 or b[:2] != b"\xff\xd8" or b[-2:] != b"\xff\xd9":
          return None
      i, jfif, sof = 2, False, None
      while i + 4 <= len(b) and b[i] == 0xff:
          m, ln = b[i + 1], struct.unpack_from(">H", b, i + 2)[0]
          if m == 0xe0 and b[i + 4:i + 9] == b"JFIF\0":
              jfif = True
          if m == 0xc0:
              h, w, nc = struct.unpack_from(">HHB", b, i + 5)
              sof = (w, h, [tuple(b[i + 10 + 3 * k:i + 13 + 3 * k]) for k in range(nc)])
          if m == 0xda:
              break
          i += 2 + ln
      return sof if jfif else None

  jw, jh = 320, 240
  nv = bytearray(jw * jh * 3 // 2)
  for y in range(jh):
      for x in range(jw):
          nv[y * jw + x] = 30 + x * 180 // jw + y * 20 // jh
  for y in range(jh // 2):
      for x in range(jw // 2):
          nv[jw * jh + y * jw + 2 * x] = 90 + x * 80 // (jw // 2)        # V
          nv[jw * jh + y * jw + 2 * x + 1] = 170 - y * 60 // (jh // 2)   # U
  nvf, jpf, jps = os.path.join(W, "in.nv21"), os.path.join(W, "o.jpg"), os.path.join(W, "os.jpg")
  with open(nvf, "wb") as f:
      f.write(nv)
  rc, out = run([G, "jpeg", "--from", nvf, "--size", "%dx%d" % (jw, jh), "-o", jpf], timeout=60)
  ymin, ymax = min(nv[:jw * jh]), max(nv[:jw * jh])
  check(rc == 0 and out.startswith("OK jpeg %dx%d q=80 scale=1 range=full y=%d..%d enc_ms=" % (jw, jh, ymin, ymax)),
        "aegrab jpeg --from: OK line (%s)" % out.strip()[:120])
  b = open(jpf, "rb").read() if os.path.exists(jpf) else b""
  ji = jpeg_info(b)
  check(ji is not None and ji[0] == jw and ji[1] == jh and [c[1] for c in ji[2]] == [0x22, 0x11, 0x11],
        "jpeg: baseline JFIF, SOF0 %dx%d, YCbCr 4:2:0 (ARM build)" % (jw, jh))
  try:
      from PIL import Image
      import io
      im = Image.open(io.BytesIO(b))
      im.draft("YCbCr", im.size)
      ycc = im.convert("YCbCr").tobytes() if b else b""
      se = sum((ycc[3 * k] - nv[k]) ** 2 for k in range(0, jw * jh, 7)) / len(range(0, jw * jh, 7))
      psnr = 10 * math.log10(255 * 255 / se) if se > 0 else 99
      ccr = sum(ycc[3 * (y * jw + x) + 2] - nv[jw * jh + (y // 2) * jw + 2 * (x // 2)] for y in range(0, jh, 9) for x in range(0, jw, 9))
      check(psnr > 35 and abs(ccr) / ((jh // 9 + 1) * (jw // 9 + 1)) < 3, "jpeg: decoded luma / Cr match the NV21 input (PSNR %.1f dB)" % psnr)
  except ImportError:
      print("  note: no PIL - pixel comparison skipped")
  rc, out = run([G, "jpeg", "--from", nvf, "--size", "%dx%d" % (jw, jh), "-o", jps, "--scale", "2", "--quality", "50", "--range", "limited"], timeout=60)
  bs = open(jps, "rb").read() if os.path.exists(jps) else b""
  js = jpeg_info(bs)
  check(rc == 0 and "OK jpeg %dx%d q=50 scale=2 range=limited" % (jw // 2, jh // 2) in out and js is not None and js[:2] == (jw // 2, jh // 2)
        and len(bs) < len(b), "jpeg --scale 2 --quality 50 --range limited: %dx%d, smaller (%d < %d bytes)" % (jw // 2, jh // 2, len(bs), len(b)))
  rc, out = run([G, "jpeg", "--from", nvf, "-o", jpf], timeout=30)
  check(rc == 1 and "NV21 needs" in out, "jpeg --from with the wrong size -> exit 1")
  rc, out = run([G, "jpeg", "--from", os.path.join(W, "nope.nv21"), "-o", jpf], timeout=30)
  check(rc == 1 and "cannot read" in out, "jpeg --from a missing file -> exit 1")
  rc, out = run([G, "jpeg", "--from", nvf, "--size", "322x240", "-o", jps, "--scale", "2"], timeout=30)
  check(rc == 1, "jpeg --scale 2 of a width not divisible by 4 -> exit 1")
  for bad in (["jpeg", "-o", "x", "--quality", "0"], ["jpeg", "-o", "x", "--quality", "101"], ["jpeg", "-o", "x", "--scale", "3"],
              ["jpeg", "-o", "x", "--range", "tv"], ["yuv", "-o", "x", "--quality", "80"], ["dng", "-o", "x", "--scale", "2"],
              ["raw", "-o", "x", "--max-age-ms", "100"], ["yuv", "--from", nvf, "-o", "x"], ["jpeg", "-o", "x", "--max-age-ms", "-1"]):
      rc, out = run([G] + bad)
      check(rc == 2, "aegrab %s -> exit 2" % " ".join(bad[:4]))
  rc, out = run([G, "jpeg", "-o", os.path.join(W, "g.jpg"), "--max-age-ms", "200"], timeout=30)
  check(rc == 2 and "/dev/vpss not accessible" in out and not os.path.exists(os.path.join(W, "g.jpg")), "aegrab jpeg (grab) without /dev/vpss -> exit 2, no output")
  rc, out = run([G, "--help"])
  check(rc == 0 and "/api/jpeg" in out and "--quality" in out and "--max-age-ms" in out, "aegrab --help documents jpeg")


print("\nintegration: %d passed, %d failed  (work dir %s)" % (PASS, FAIL, W))
sys.exit(1 if FAIL else 0)
