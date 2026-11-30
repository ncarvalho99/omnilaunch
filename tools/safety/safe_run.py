#!/usr/bin/env python3
"""Bounded Docker execution for builds, tests, sanitizers and audits.

Every run gets: storage preflight, per-container log limits verified before
start, an in-container timeout plus an external watchdog, a storage monitor,
an output-flood circuit breaker, owned-container cleanup and a classified
result. Standard library only. See tools/safety/README.md.

Exit codes: 0 PASS, 1 FAIL, 2 BLOCKED_ENV, 3 TIMEOUT, 4 ABORTED_OUTPUT_FLOOD,
5 ABORTED_STORAGE_GUARD, 6 NOT_RUN, 7 INCONCLUSIVE.
"""
import argparse
import collections
import datetime
import hashlib
import json
import math
import os
import platform
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
import uuid
from pathlib import Path

EXIT = {"PASS": 0, "FAIL": 1, "BLOCKED_ENV": 2, "TIMEOUT": 3, "ABORTED_OUTPUT_FLOOD": 4,
        "ABORTED_STORAGE_GUARD": 5, "NOT_RUN": 6, "INCONCLUSIVE": 7}

# name: (default timeout seconds, default output cap in MB, per-file write cap in MB)
CLASSES = {
    "smoke": (30, 20, 512),
    "test": (120, 20, 512),
    "suite": (900, 20, 1024),
    "audit": (900, 20, 1024),
    "sanitizer": (120, 20, 512),
    "sanitizer-suite": (900, 20, 1024),
    # A cold full cross-build legitimately exceeds the test limits (observed 4-13 min).
    "build": (3600, 20, 4096),
}
SANITIZER_CLASSES = ("sanitizer", "sanitizer-suite")
MIN_START_GB = 30.0
MIN_RUN_GB = 20.0
INTERNAL_MIN_GB = 10.0
INTERNAL_MAX_PCT = 90
MAX_MONITOR_INTERVAL = 5.0
KILL_AFTER = 5
WATCHDOG_GRACE = 20
LOG_MAX_SIZE = "20m"
LOG_MAX_FILE = "3"
LOG_ARGS = ["--log-driver=json-file", "--log-opt", "max-size=" + LOG_MAX_SIZE,
            "--log-opt", "max-file=" + LOG_MAX_FILE, "--restart=no"]
LABEL = "omnilaunch.safe"
BUILD_IMAGE = "switchu-build:latest"
PROBE_IMAGE = "alpine:3.20"
SANITIZER_SLOT = "omnilaunch-sanitizer-slot"  # one name per daemon: the cross-session sanitizer mutex
PROTECTED_IMAGES = ("switchu-build:", "akitaonrails/", "alpine:")
IMAGE_BUILD_TIMEOUT = 1800
MAX_TIMEOUT = 4 * 3600
MAX_OUTPUT_MB = 100
MOUNT_RE = re.compile(r"^(?P<src>(?:[A-Za-z]:)?[^:]+):(?P<dst>/[^:]*)(?::(?P<mode>ro|rw))?$")
VOLUME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]+:/[^:]*(:(ro|rw))?$")
GATE_MAX_AGE_H = 24
SAMPLE_BYTES = 64 * 1024
DEADLY_LIMIT = 3
SAME_LINE_LIMIT = 500
CRASH_LINE_LIMIT = 20

CRASH_RE = re.compile(rb"DEADLYSIGNAL|==\d+==\s*(ERROR|FATAL|WARNING): |Segmentation fault|core dumped|^Aborted|"
                      rb"stack smashing detected|double free or corruption|Shadow memory range interleaves|"
                      rb"unexpected memory mapping")
ENOSPC_RE = re.compile(rb"No space left on device|\bENOSPC\b")
EROFS_RE = re.compile(rb"Read-only file system|\bEROFS\b")
FINDING_RE = re.compile(rb"ERROR: (Address|Leak|HWAddress|Memory)Sanitizer|(WARNING|ERROR|FATAL): ThreadSanitizer|"
                        rb"AddressSanitizer:DEADLYSIGNAL|UndefinedBehaviorSanitizer|: runtime error: ")
REPORT_RE = re.compile(rb"==\d+==\s*ERROR: \w*Sanitizer|(WARNING|ERROR|FATAL): \w*Sanitizer|"
                       rb"UndefinedBehaviorSanitizer|Sanitizer:DEADLYSIGNAL|"
                       rb"\.(c|cc|cpp|cxx|h|hpp):\d+:\d+: runtime error: ")
SANITIZER_USE_RE = re.compile(r"-fsanitize|\b(?:A|UB|T|L)SAN_OPTIONS\b")
FORBIDDEN_RE = re.compile(r"\bsetarch\b|mmap_rnd_bits\s*=|randomize_va_space|\bsysctl\s+(?:-\S+\s+)*-w\b")
SECRET_NAME_RE = re.compile(r"KEY|SECRET|TOKEN|PASS|CREDENTIAL", re.I)


class NotRun(Exception):
    pass


def utcnow():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def state_dir():
    """Blocks and gate records are machine-wide, so another evidence root cannot skip them."""
    override = os.environ.get("OMNILAUNCH_SAFETY_STATE_DIR")  # fixtures only
    if override:
        return Path(override)
    if os.name == "nt":
        return Path(os.environ["LOCALAPPDATA"]) / "omnilaunch-safety"
    return Path.home() / ".local" / "state" / "omnilaunch-safety"


def lease(name, busy):
    """Exclusive lock in the shared state directory; released automatically if this process dies."""
    folder = state_dir() / "locks"
    folder.mkdir(parents=True, exist_ok=True)
    fh = open(folder / (name + ".lock"), "a+b")
    try:
        if os.name == "nt":
            import msvcrt
            fh.seek(0)
            msvcrt.locking(fh.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(fh, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        fh.close()
        raise NotRun(busy)
    return fh


def spawn_contained(command):
    """Start a client whose whole process tree dies with this wrapper (Windows job object).

    The process is created suspended and resumed only once it is inside the job."""
    pipes = dict(stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
    if os.name != "nt":
        return subprocess.Popen(command, start_new_session=True, **pipes), None
    import ctypes
    from ctypes import wintypes

    class Basic(ctypes.Structure):
        _fields_ = [("a", ctypes.c_int64), ("b", ctypes.c_int64), ("LimitFlags", wintypes.DWORD),
                    ("c", ctypes.c_size_t), ("d", ctypes.c_size_t), ("e", wintypes.DWORD),
                    ("f", ctypes.c_size_t), ("g", wintypes.DWORD), ("h", wintypes.DWORD)]

    class Extended(ctypes.Structure):
        _fields_ = [("Basic", Basic), ("Io", ctypes.c_uint64 * 6), ("p", ctypes.c_size_t),
                    ("q", ctypes.c_size_t), ("r", ctypes.c_size_t), ("s", ctypes.c_size_t)]

    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.CreateJobObjectW.restype = wintypes.HANDLE
    k32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    k32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    ntdll = ctypes.WinDLL("ntdll")
    ntdll.NtResumeProcess.argtypes = [wintypes.HANDLE]
    job = k32.CreateJobObjectW(None, None)
    info = Extended()
    info.Basic.LimitFlags = 0x2000  # KILL_ON_JOB_CLOSE
    if not (job and k32.SetInformationJobObject(job, 9, ctypes.byref(info), ctypes.sizeof(info))):
        release_job(job)
        raise NotRun("cannot create a job object for the build client")
    proc = None
    try:
        proc = subprocess.Popen(command, creationflags=0x00000004, **pipes)  # CREATE_SUSPENDED
        if not k32.AssignProcessToJobObject(job, int(proc._handle)):
            raise NotRun("cannot contain the build client process tree")
        if ntdll.NtResumeProcess(int(proc._handle)) != 0:
            raise NotRun("cannot resume the contained build client")
        return proc, job
    except BaseException:
        if proc:
            proc.kill()
            proc.wait(10)
            proc.stdout.close()
        release_job(job)
        raise


def release_job(job):
    if job:
        import ctypes
        from ctypes import wintypes
        k32 = ctypes.WinDLL("kernel32")
        k32.CloseHandle.argtypes = [wintypes.HANDLE]
        k32.CloseHandle(job)


def docker_bin():
    found = shutil.which("docker")
    if found:
        return found
    candidate = r"C:\Program Files\Docker\Docker\resources\bin\docker.exe"
    if os.path.isfile(candidate):
        return candidate
    raise NotRun("docker CLI not found")


def docker(*args, timeout=30):
    """Run a short docker command. Returns (rc, text); rc is None on timeout/launch failure."""
    try:
        p = subprocess.run([docker_bin(), *args], capture_output=True, timeout=timeout)
    except (subprocess.TimeoutExpired, OSError) as e:
        return None, type(e).__name__
    out = p.stdout if p.returncode == 0 else p.stderr or p.stdout
    return p.returncode, out.decode("utf-8", "replace").strip()


# ---------------------------------------------------------------- storage

def docker_storage_path():
    """Host path whose volume receives Docker's writes (the VHDX on Windows)."""
    override = os.environ.get("OMNILAUNCH_DOCKER_VHDX")
    if override:
        if os.path.isfile(override) and override.lower().endswith(".vhdx"):
            return override
        if os.name != "nt" and os.path.isdir(override):
            return override
        raise NotRun("OMNILAUNCH_DOCKER_VHDX must name the existing Docker .vhdx file")
    if os.name == "nt":
        local = os.environ.get("LOCALAPPDATA", "")
        roots = [os.path.join(local, "Docker", "wsl")]
        settings = os.path.join(os.environ.get("APPDATA", ""), "Docker", "settings-store.json")
        try:
            data = json.loads(Path(settings).read_text(encoding="utf-8-sig"))
            for key in ("CustomWslDistroDir", "customWslDistroDir", "DataFolder", "dataFolder"):
                if data.get(key):
                    roots.insert(0, data[key])
        except (OSError, ValueError):
            pass
        found = set()
        for root in roots:
            for rel in (("disk", "docker_data.vhdx"), ("docker_data.vhdx",), ("data", "ext4.vhdx")):
                p = os.path.join(root, *rel)
                if os.path.isfile(p):
                    found.add(os.path.normcase(os.path.abspath(p)))
        if len(found) == 1:
            return found.pop()
        raise NotRun("Docker VHDX not identified (%d candidates); set OMNILAUNCH_DOCKER_VHDX to the active one"
                     % len(found))
    rc, root = docker("info", "--format", "{{.DockerRootDir}}")
    if rc == 0 and os.path.isdir(root):
        return root
    raise NotRun("Docker data root is not readable from this host; set OMNILAUNCH_DOCKER_VHDX")


def require_local_daemon():
    """The monitored volume only means something for the local Docker daemon."""
    host = os.environ.get("DOCKER_HOST")
    if not host:
        rc, host = docker("context", "inspect", "--format", "{{.Endpoints.docker.Host}}")
        if rc != 0:
            raise NotRun("cannot determine the Docker endpoint")
    if not host.startswith(("npipe://", "unix://")):
        raise NotRun("the Docker endpoint is not local; storage cannot be monitored")


def free_gb(path):
    """Free space of the volume holding path. The simulation file can only LOWER the reading."""
    p = Path(path).resolve()
    if not p.exists():
        raise OSError("monitored path disappeared: %s" % p)
    if p.is_file():
        p = p.parent
    value = shutil.disk_usage(p).free / 1024 ** 3
    sim = os.environ.get("OMNILAUNCH_SAFETY_SIMULATE_FREE_FILE")
    if sim:
        try:
            value = min(value, float(Path(sim).read_text().strip()))
        except FileNotFoundError:
            pass
    return value


def storage_snapshot(paths):
    return {name: round(free_gb(p), 2) for name, p in paths.items()}


# ---------------------------------------------------------------- preflight

def running_containers():
    rc, out = docker("ps", "--no-trunc", "--format", "{{json .}}")
    if rc != 0:
        raise NotRun("cannot list containers")
    return [json.loads(line) for line in out.splitlines() if line.strip()]


def image_id(image):
    rc, out = docker("image", "inspect", "--format", "{{.Id}}", image)
    if rc != 0:
        if rc is None or "no such image" not in out.lower():
            raise NotRun("Docker could not be queried for image %s: %s" % (image, out[-200:]))
        raise NotRun("image %s is not available locally (no implicit pull)" % image)
    return out


def internal_fs(image, session):
    name = "omnilaunch-safe-probe-" + uuid.uuid4().hex  # unique even if two callers share a session value
    rc, out = docker("run", "--rm", "--pull=never", "--network=none", *LOG_ARGS,
                     "--name", name,
                     "--label", LABEL + "=1", "--label", "omnilaunch.session=" + session,
                     "--entrypoint", "sh", image, "-c",
                     "timeout -s KILL 20 sh -c 'touch /tmp/.probe && df -Pk /'", timeout=60)
    if rc != 0:
        docker("rm", "-f", name)
        raise NotRun("Docker filesystem probe failed (read-only or unavailable): %s" % out[-300:])
    fields = out.splitlines()[-1].split()
    return {"free_gb": round(int(fields[3]) / 1024 ** 2, 2), "used_pct": int(fields[4].rstrip("%"))}


def preflight(image, evidence_root, extra_paths, session, min_start, klass):
    report = {"utc": utcnow()}
    rc, out = docker("version", "--format", "{{.Server.Version}} {{.Server.Os}}/{{.Server.Arch}}")
    if rc != 0:
        raise NotRun("Docker Engine unavailable: %s" % out[-300:])
    report["engine"] = out
    require_local_daemon()
    Path(evidence_root).mkdir(parents=True, exist_ok=True)
    paths = {"docker_volume": docker_storage_path(), "evidence": str(evidence_root), **extra_paths}
    report["storage_paths"] = paths
    try:
        report["free_gb"] = storage_snapshot(paths)
    except (OSError, ValueError) as e:
        raise NotRun("storage monitoring unavailable: %s" % e)
    low = {k: v for k, v in report["free_gb"].items() if v < min_start}
    if low:
        raise NotRun("free space below %.0f GB: %s" % (min_start, low))
    report["image_id"] = image_id(image)
    others = running_containers()
    report["running_containers"] = [{"name": c.get("Names"), "image": c.get("Image"), "status": c.get("Status")}
                                    for c in others]
    test_like = [c for c in others
                 if LABEL + "=1" in c.get("Labels", "") or c.get("Image") in (BUILD_IMAGE, image)]
    report["running_test_like"] = [c.get("Names") for c in test_like]
    for c in test_like:
        m = re.search(r"omnilaunch\.deadline=(\d+)", c.get("Labels", ""))
        if m and time.time() > int(m.group(1)):
            raise NotRun("container %s outlived its deadline (orphan of an earlier session); "
                         "its owner must stop it" % c.get("Names"))
    if klass in SANITIZER_CLASSES and test_like:
        raise NotRun("sanitizer parallelism is 1 and test containers are active: %s"
                     % report["running_test_like"])
    rc, out = docker("info", "--format", "{{.LoggingDriver}}")
    report["daemon_default_log_driver"] = out if rc == 0 else "unknown"
    report["internal_fs"] = internal_fs(image, session)
    fs = report["internal_fs"]
    if fs["free_gb"] < INTERNAL_MIN_GB or fs["used_pct"] > INTERNAL_MAX_PCT:
        raise NotRun("Docker internal filesystem too full: %s" % fs)
    return report


# ---------------------------------------------------------------- output breaker

class OutputBreaker:
    """Consumes the attached output, keeps bounded evidence and trips on floods."""

    def __init__(self, log_path, cap_bytes, echo=False, mirror=None):
        self.logs = [open(log_path, "wb")]
        if mirror:
            Path(mirror).parent.mkdir(parents=True, exist_ok=True)
            self.logs.append(open(mirror, "wb"))
        self.cap = cap_bytes
        self.echo = echo
        self.total = 0
        self.head = bytearray()
        self.tail = bytearray()
        self.partial = b""
        self.last = None
        self.same = 0
        self.deadly = 0
        self.crash = collections.Counter()
        self.findings = False
        self.report = False
        self.trip = None  # (status, reason)
        self.tripped = threading.Event()

    def _trip(self, status, reason):
        if not self.trip:
            self.trip = (status, reason)
            self.tripped.set()

    def feed(self, chunk):
        room = self.cap - self.total
        self.total += len(chunk)
        if room > 0 and not self.trip:  # after a trip only the bounded tail sample grows
            for log in self.logs:
                log.write(chunk[:room])
                log.flush()
        if len(self.head) < SAMPLE_BYTES:
            self.head += chunk[:SAMPLE_BYTES - len(self.head)]
        self.tail += chunk[-SAMPLE_BYTES:]
        del self.tail[:-SAMPLE_BYTES]
        lines = (self.partial + chunk).split(b"\n")
        self.partial = lines.pop()
        if len(self.partial) > SAMPLE_BYTES:
            lines.append(self.partial)
            self.partial = b""
        for line in lines:
            if self.trip:
                break
            self.line(line)
        if self.total > self.cap:
            self._trip("ABORTED_OUTPUT_FLOOD", "output exceeded %d bytes" % self.cap)
        if self.echo and not self.trip and room > 0:  # after parsing: a stalled console cannot hide a trigger
            try:
                sys.stdout.buffer.write(chunk[:room])
                sys.stdout.flush()
            except (OSError, ValueError):  # the reader of our console went away; evidence files go on
                self.echo = False
                drop_console()

    def line(self, line):
        line = line.rstrip(b"\r")
        if ENOSPC_RE.search(line):
            self._trip("ABORTED_STORAGE_GUARD", "ENOSPC reported in output")
        if EROFS_RE.search(line):
            self._trip("ABORTED_STORAGE_GUARD", "EROFS reported in output")
        if FINDING_RE.search(line):
            self.findings = True
        if REPORT_RE.search(line):
            self.report = True
        if not line.strip():
            return
        self.same = self.same + 1 if line == self.last else 1
        self.last = line
        if self.same >= SAME_LINE_LIMIT:
            self._trip("ABORTED_OUTPUT_FLOOD", "%d identical consecutive lines" % self.same)
        if b"Sanitizer:DEADLYSIGNAL" in line:
            self.deadly += line.count(b"DEADLYSIGNAL")
            if self.deadly >= DEADLY_LIMIT:
                self._trip("ABORTED_OUTPUT_FLOOD", "repeated DEADLYSIGNAL")
        if CRASH_RE.search(line) and len(self.crash) < 10000:
            key = line[:200]
            self.crash[key] += 1
            if self.crash[key] >= CRASH_LINE_LIMIT:
                self._trip("ABORTED_OUTPUT_FLOOD", "identical crash message repeated")

    def consume(self, stream):
        try:
            while True:
                chunk = stream.read1(65536)
                if not chunk:
                    break
                self.feed(chunk)
                if self.total > self.cap:
                    break
            while stream.read1(65536):  # drain without storing so the client can exit
                pass
        except Exception as e:  # lost evidence or lost stream must never end in PASS
            full = getattr(e, "errno", None) == 28
            self._trip("ABORTED_STORAGE_GUARD" if full else "INCONCLUSIVE", "output capture failed: %r" % e)

    def finalize(self):
        """Parse an unterminated last line. Must run before the result is classified."""
        partial, self.partial = self.partial, b""
        if partial:
            self.line(partial)

    def close(self, directory):
        self.finalize()
        for log in self.logs:
            log.close()
        (directory / "head.log").write_bytes(bytes(self.head))
        (directory / "tail.log").write_bytes(bytes(self.tail))


# ---------------------------------------------------------------- execution

def signature(image_ident, command, klass):
    return hashlib.sha256(json.dumps([image_ident, command, klass]).encode()).hexdigest()[:16]


def container_runtime(state, fallback):
    """Seconds the container really ran, so client startup latency cannot fake a timeout."""
    try:
        times = [datetime.datetime.fromisoformat(state[k][:19] + "." + (state[k][20:-1] + "000000")[:6])
                 for k in ("StartedAt", "FinishedAt")]
        seconds = (times[1] - times[0]).total_seconds()
        return seconds if seconds >= 0 else fallback
    except (KeyError, TypeError, ValueError):
        return fallback


def classify(trip, state, elapsed, timeout, breaker_findings, klass, report=False):
    """Pure classification. A trip or timeout can never become PASS."""
    if trip:
        return trip
    if state is None:
        return "INCONCLUSIVE", "container state could not be read"
    if state.get("Running"):
        return "INCONCLUSIVE", "attach ended while the container was still running"
    if state.get("Error"):
        return "INCONCLUSIVE", "container start error: %s" % state["Error"][:200]
    code = state.get("ExitCode")
    if state.get("Status", "exited") != "exited" or str(state.get("StartedAt", "x")).startswith("0001-"):
        return "INCONCLUSIVE", "the container never reached a started and exited state"
    runtime = container_runtime(state, elapsed)
    if runtime >= timeout or (code != 0 and runtime >= timeout - 0.1):
        return "TIMEOUT", "in-container limit of %ss reached (exit %s)" % (timeout, code)
    if state.get("OOMKilled"):
        return "INCONCLUSIVE", "container was OOM-killed"
    if code != 0:
        return "FAIL", "exit code %s" % code
    if klass in SANITIZER_CLASSES and breaker_findings:
        return "FAIL", "sanitizer reported findings despite exit code 0"
    if klass not in SANITIZER_CLASSES and report:
        return "FAIL", "sanitizer report in a run that did not use a sanitizer class and its gate"
    return "PASS", "exit code 0, no triggers"


def required_sanitizers(args):
    found = set(filter(None, (args.sanitizers or "").split(",")))
    for m in re.finditer(r"-fsanitize=([a-z,\-]+)", " ".join(args.command)):
        found.update(x for x in m.group(1).split(",") if x in ("address", "undefined", "thread", "leak"))
    return sorted(found)


def gate_path(ident):
    return state_dir() / "gate" / (ident.split(":")[-1] + ".json")


def check_gate(ident, names, compiler):
    if not names:
        raise NotRun("sanitizer runs must declare --sanitizers (address,undefined,thread,leak)")
    try:
        gate = json.loads(gate_path(ident).read_text())
    except (OSError, ValueError):
        raise NotRun("no sanitizer compatibility gate for this image; run the 'gate' command first")
    rc, info = docker("info", "--format", "{{.ID}} {{.KernelVersion}}")
    daemon, _, kernel = info.partition(" ")
    if rc != 0 or gate.get("image_id") != ident or gate.get("daemon_id") != daemon:
        raise NotRun("the gate record belongs to another image or Docker daemon")
    for name in names:
        key = "%s:%s" % (compiler, name)
        entry = gate.get("results", {}).get(key)
        if not entry:
            raise NotRun("gate has no result for '%s'" % key)
        if entry["status"] != "PASS":
            raise NotRun("gate for '%s' is %s; the suite is blocked" % (key, entry["status"]))
        age = time.time() - entry["epoch"]
        if rc != 0 or entry["kernel"] != kernel or age > GATE_MAX_AGE_H * 3600:
            raise NotRun("gate for '%s' is stale (kernel changed or older than %dh)" % (key, GATE_MAX_AGE_H))


def validate(args):
    default_timeout, default_cap, _ = CLASSES[args.klass]
    text = " ".join(args.command + [args.entrypoint or ""] + args.env)
    if not args.command:
        raise NotRun("no command given (use -- before it)")
    if FORBIDDEN_RE.search(text):
        raise NotRun("command changes ASLR or kernel settings; that needs a separate owner approval")
    if SANITIZER_USE_RE.search(text) and args.klass not in SANITIZER_CLASSES:
        raise NotRun("instrumented command must use --class sanitizer or sanitizer-suite")
    if args.klass in SANITIZER_CLASSES and "clang" in text and "clang" not in args.compiler:
        raise NotRun("the command uses clang; declare it with --compiler so the matching gate is checked")
    args.timeout = default_timeout if args.timeout is None else args.timeout
    args.max_output_mb = default_cap if args.max_output_mb is None else args.max_output_mb
    if not (0 < args.timeout <= MAX_TIMEOUT and 0 < args.max_output_mb <= MAX_OUTPUT_MB):
        raise NotRun("timeout must be 1..%d s and output 1..%d MB" % (MAX_TIMEOUT, MAX_OUTPUT_MB))
    if not all(math.isfinite(v) and v > 0 for v in (args.min_start_gb, args.min_run_gb)):
        raise NotRun("storage thresholds must be finite positive numbers")
    for spec in args.volume:
        if not VOLUME_RE.match(spec):
            raise NotRun("--volume takes a named volume only (name:/path[:ro]); use --mount for host paths")
    for spec in args.mount:
        if not os.path.isabs(mount_parts(spec)[0]):
            raise NotRun("--mount needs an absolute host path")
    if (args.timeout > default_timeout or args.max_output_mb > default_cap) and not args.justification:
        raise NotRun("limits above the class default need --justification")
    if (args.min_start_gb < MIN_START_GB or args.min_run_gb < MIN_RUN_GB) and not (
            args.justification and args.approved_by):
        raise NotRun("lower storage thresholds need --justification and --approved-by")
    if not 0 < args.monitor_interval <= MAX_MONITOR_INTERVAL:
        raise NotRun("--monitor-interval must be within (0, %s]" % MAX_MONITOR_INTERVAL)
    for item in args.env:
        if "=" in item and SECRET_NAME_RE.search(item.split("=", 1)[0]):
            raise NotRun("pass secret variables by name only (--env NAME)")
    for spec in args.mount + args.volume + [args.workdir or ""]:
        if re.search(r"Program Files[/\\]Git", spec):
            raise NotRun("a container path was rewritten by Git Bash; set MSYS_NO_PATHCONV=1")
        if "docker.sock" in spec:
            raise NotRun("mounting the Docker socket is not allowed")


def mount_parts(spec):
    """(host source, mode) of the only accepted bind form: host:/container[:ro|rw]."""
    m = MOUNT_RE.match(spec)
    if not m:
        raise NotRun("unsupported --mount form (use host:/container[:ro|rw]): %s" % spec)
    return m.group("src"), m.group("mode") or "rw"


def host_paths(mounts):
    """Writable bind sources, which also need free space."""
    out = {}
    for i, spec in enumerate(mounts):
        src, mode = mount_parts(spec)
        if mode != "ro" and os.path.isabs(src):
            out["mount%d" % i] = src
    return out


def create_args(args, name, session, owner="dry-run"):
    _, _, fsize_mb = CLASSES[args.klass]
    deadline = int(time.time() + args.timeout + KILL_AFTER + WATCHDOG_GRACE + 60)
    out = ["create", "--pull=never", "--name", name, *LOG_ARGS, "--init",
           "--label", LABEL + "=1", "--label", "omnilaunch.session=" + session,
           "--label", "omnilaunch.owner=" + owner,
           "--label", "omnilaunch.class=" + args.klass, "--label", "omnilaunch.deadline=%d" % deadline,
           "--network", args.network, "--pids-limit", "4096",
           "--ulimit", "fsize=%d" % (fsize_mb * 1024 * 1024), "--ulimit", "core=0"]
    for m in args.mount + args.volume:
        out += ["-v", m]
    for e in args.env:
        out += ["-e", e]
    if args.workdir:
        out += ["-w", args.workdir]
    inner = ([args.entrypoint] if args.entrypoint else []) + args.command
    return out + ["--entrypoint", "timeout", getattr(args, "image_ref", None) or args.image, "-s", "TERM", "-k", str(KILL_AFTER),
                  str(args.timeout), *inner]


def verify_container(cid, network, fsize):
    rc, out = docker("inspect", "--format", "{{json .HostConfig}}", cid)
    if rc != 0:
        raise NotRun("cannot inspect the created container")
    hc = json.loads(out)
    log = hc.get("LogConfig") or {}
    effective = {"log_driver": log.get("Type"), "log_opts": log.get("Config") or {},
                 "restart": (hc.get("RestartPolicy") or {}).get("Name"),
                 "privileged": hc.get("Privileged"), "security_opt": hc.get("SecurityOpt"),
                 "network": hc.get("NetworkMode"), "pids_limit": hc.get("PidsLimit"),
                 "ulimits": hc.get("Ulimits")}
    if (effective["log_driver"] != "json-file"
            or effective["log_opts"].get("max-size") != LOG_MAX_SIZE
            or effective["log_opts"].get("max-file") != LOG_MAX_FILE
            or effective["restart"] not in ("no", "")
            or effective["network"] != network or effective["pids_limit"] != 4096
            or not any(u.get("Name") == "fsize" and u.get("Hard") == fsize for u in effective["ulimits"] or [])
            or effective["privileged"] or effective["security_opt"]):
        raise NotRun("effective container configuration is not the bounded one: %s" % effective)
    return effective


def remove_owned(owner):
    """Remove only containers carrying this invocation's private token; confirm none remain."""
    query = ("ps", "-a", "-q", "--no-trunc", "--filter", "label=omnilaunch.owner=" + owner)
    rc, out = docker(*query)
    if rc == 0:
        for cid in out.split():
            docker("rm", "-f", cid, timeout=60)
        rc, out = docker(*query)
    return rc == 0 and not out


def supervise(proc, breaker, paths, min_run_gb, interval, budget, health, kill, lowest):
    """Watch one client process. Storage, health and watchdog run independently of each other.

    Returns (first trip or None, elapsed seconds)."""
    trips, stop, abort = [], threading.Event(), threading.Event()

    def trip(status, reason):
        trips.append((status, reason))
        abort.set()

    def storage_monitor():
        while not stop.is_set():
            try:
                snap = storage_snapshot(paths)
            except Exception as e:  # monitoring lost: fail closed
                return trip("ABORTED_STORAGE_GUARD", "storage monitoring failed: %s" % e)
            for k, v in snap.items():
                lowest[k] = min(v, lowest.get(k, v))
            low = {k: v for k, v in snap.items() if v < min_run_gb}
            if low:
                return trip("ABORTED_STORAGE_GUARD", "free space below %.0f GB: %s" % (min_run_gb, low))
            stop.wait(interval)

    def health_monitor():
        while not stop.wait(10):
            if not health():  # a failure observed while the client exits still counts
                return trip("INCONCLUSIVE", "lost communication with Docker")

    start = time.monotonic()
    reader = threading.Thread(target=breaker.consume, args=(proc.stdout,), daemon=True)
    guard = threading.Thread(target=storage_monitor, daemon=True)
    pulse = threading.Thread(target=health_monitor, daemon=True)
    for t in (reader, guard, pulse):
        t.start()
    try:
        while proc.poll() is None and not abort.is_set():
            if breaker.tripped.is_set():
                trip(*breaker.trip)
            elif time.monotonic() > start + budget:
                trip("TIMEOUT", "external watchdog: container exceeded its deadline")
            abort.wait(0.1)
    finally:
        elapsed = time.monotonic() - start
        stop.set()
        if abort.is_set() or proc.poll() is None:
            kill()
        try:
            proc.wait(30)
        except subprocess.TimeoutExpired:
            proc.kill()
    reader.join(30)
    guard.join(MAX_MONITOR_INTERVAL + 1)
    pulse.join(20)
    breaker.stuck = reader.is_alive()
    if reader.is_alive() or guard.is_alive() or pulse.is_alive():
        trips.append(("INCONCLUSIVE", "output capture or a monitor did not finish"))
    if not reader.is_alive():
        breaker.finalize()
    if not guard.is_alive():  # a stalled probe is not retried; containment must not wait on it
        last = []

        def observe():
            try:
                last.append(storage_snapshot(paths))
            except Exception as e:
                last.append(e)

        probe = threading.Thread(target=observe, daemon=True)
        probe.start()
        probe.join(MAX_MONITOR_INTERVAL)
        if not last or isinstance(last[0], Exception):
            trips.append(("ABORTED_STORAGE_GUARD", "storage monitoring failed: %s" % (last or ["timed out"])[0]))
        else:
            low = {k: v for k, v in last[0].items() if v < min_run_gb}
            if low:
                trips.append(("ABORTED_STORAGE_GUARD", "free space below %.0f GB: %s" % (min_run_gb, low)))
    if elapsed > budget:
        trips.append(("TIMEOUT", "external watchdog: budget exceeded"))
    if not trips and breaker.trip:
        trips.append(breaker.trip)
    return (trips[0] if trips else None), elapsed


def new_run_dir(evidence_root, session, klass):
    run_dir = Path(evidence_root).resolve() / "runs" / (
        datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-" + session + "-" + klass)
    run_dir.mkdir(parents=True, exist_ok=True)
    return run_dir


def check_block(sig):
    if (state_dir() / "blocked" / (sig + ".json")).exists():
        raise NotRun("an equivalent run was aborted and is blocked until diagnosed (signature %s; "
                     "clear with the 'unblock' command)" % sig)


def downgrade(result, why):
    """A failed cleanup or evidence step is recorded and can never leave a PASS."""
    result["reason"] += "; " + why
    if result["status"] == "PASS":
        result["status"] = "INCONCLUSIVE"


def close_evidence(result, breaker, run_dir):
    if breaker:
        try:
            result["output_bytes_seen"] = breaker.total
            breaker.close(run_dir)
        except Exception as e:
            downgrade(result, "evidence could not be saved: %r" % e)


def close_client(proc, result, breaker=None):
    if proc:
        try:
            if proc.poll() is None:
                proc.kill()
                proc.wait(10)
            if proc.poll() is not None and not getattr(breaker, "stuck", False):
                proc.stdout.close()
        except Exception as e:
            downgrade(result, "client cleanup failed: %r" % e)


def finish(result, run_dir, block):
    """Post-abort health check, block marker and result file."""
    if result["status"] not in ("PASS", "FAIL", "NOT_RUN"):
        rc, out = docker("version", "--format", "{{.Server.Version}}", timeout=20)
        health = {"engine": out if rc == 0 else "UNAVAILABLE"}
        try:
            health["free_gb"] = storage_snapshot(result["preflight"]["storage_paths"])
        except Exception:
            health["free_gb"] = "unknown"
        result["post_abort_health"] = health
        if block and result.get("signature"):
            blocked = state_dir() / "blocked"
            try:
                blocked.mkdir(parents=True, exist_ok=True)
                (blocked / (result["signature"] + ".json")).write_text(json.dumps(
                    {"status": result["status"], "reason": result["reason"], "utc": utcnow(),
                     "evidence_dir": str(run_dir)}, indent=2))
            except OSError as e:
                downgrade(result, "block marker could not be written: %s" % e)
    result["finished"] = utcnow()
    try:
        (run_dir / "result.json").write_text(json.dumps(result, indent=2))
    except OSError as e:
        downgrade(result, "result file could not be written: %s" % e)


def append_marker(log_file, result):
    if log_file:  # completion marker for callers that poll the log
        try:
            with open(log_file, "ab") as log:
                log.write(("\nRESULT %s: %s\n" % (result["status"], result["reason"])).encode("utf-8", "replace"))
        except OSError as e:
            downgrade(result, "completion marker could not be written: %s" % e)


def execute(args):
    """Run one bounded container. Returns the result dict (also written to disk)."""
    session = args.session or uuid.uuid4().hex[:12]
    evidence_root = Path(args.evidence_root).resolve()
    run_dir = new_run_dir(evidence_root, session, args.klass)
    git_commits = {}
    for m in (getattr(args, "mount", []) or []):
        mat = MOUNT_RE.match(m)
        host_p = mat.group("src") if mat else m.split(":")[0]
        try:
            h = subprocess.check_output(["git", "-C", host_p, "rev-parse", "HEAD"], stderr=subprocess.DEVNULL).decode().strip()
            git_commits[host_p] = h
        except Exception:
            pass
    result = {"status": "NOT_RUN", "reason": "", "session": session, "class": args.klass,
              "image": args.image, "command": args.command, "env_names": [e.split("=")[0] for e in args.env],
              "started": utcnow(), "evidence_dir": str(run_dir), "state_dir": str(state_dir()),
              "mounts": getattr(args, "mount", []), "git_commits": git_commits}
    cid = proc = breaker = held = None
    owner = uuid.uuid4().hex  # never taken from the caller
    try:
        validate(args)
        result["limits"] = {"timeout_s": args.timeout, "max_output_mb": args.max_output_mb,
                            "docker_log": [LOG_MAX_SIZE, LOG_MAX_FILE],
                            "file_write_cap_mb": CLASSES[args.klass][2],
                            "min_start_gb": args.min_start_gb, "min_run_gb": args.min_run_gb,
                            "monitor_interval_s": args.monitor_interval}
        for key in ("justification", "approved_by"):
            if getattr(args, key):
                result[key] = getattr(args, key)
        ident = result["image_id"] = args.image_ref = image_id(args.image)
        result["signature"] = signature(ident, [args.entrypoint, *args.command], args.klass)
        held = lease("run-" + result["signature"], "an identical run is already in progress")
        check_block(result["signature"])
        mounts = host_paths(args.mount)
        if args.log_file:
            Path(args.log_file).parent.mkdir(parents=True, exist_ok=True)
            mounts["log_file"] = str(Path(args.log_file).resolve().parent)
        result["preflight"] = preflight(args.image, evidence_root, mounts, session,
                                        args.min_start_gb, args.klass)
        sanitizer = args.klass in SANITIZER_CLASSES
        if sanitizer and not args.is_gate:
            check_gate(ident, required_sanitizers(args), args.compiler)
        name = SANITIZER_SLOT if sanitizer else "omnilaunch-safe-%s-%s" % (args.klass, session)
        rc, out = docker(*create_args(args, name, session, owner), timeout=60)
        if rc != 0:
            if not remove_owned(owner):  # a create that timed out may still have happened
                result["reason_detail"] = "creation outcome could not be reconciled"
            if "already in use" in out:
                raise NotRun("another session holds the sanitizer slot (container %s); sanitizer parallelism "
                             "is 1. A stale stopped slot is removed only with 'reclaim'" % name)
            raise NotRun("docker create failed: %s" % out[-400:])
        cid = out.splitlines()[-1]
        result["container"] = {"name": name, "id": cid, "effective": verify_container(
            cid, args.network, CLASSES[args.klass][2] * 1024 * 1024)}

        breaker = OutputBreaker(run_dir / "output.log", args.max_output_mb * 1024 * 1024, args.echo,
                                args.log_file)
        proc = subprocess.Popen([docker_bin(), "start", "-a", cid], stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        lowest = result["lowest_free_gb"] = dict(result["preflight"]["free_gb"])
        trip, elapsed = supervise(
            proc, breaker, result["preflight"]["storage_paths"], args.min_run_gb, args.monitor_interval,
            args.timeout + KILL_AFTER + WATCHDOG_GRACE,
            health=lambda: docker("inspect", "--format", "{{.State.Running}}", cid, timeout=15)[0] == 0,
            kill=lambda: docker("kill", cid, timeout=30), lowest=lowest)
        rc, out = docker("inspect", "--format", "{{json .State}}", cid)
        state = json.loads(out) if rc == 0 else None
        result["state"] = state and {k: state.get(k) for k in
                                     ("Status", "Running", "ExitCode", "OOMKilled", "StartedAt", "FinishedAt")}
        result["elapsed_s"] = round(elapsed, 2)
        result["client_exit"] = proc.returncode
        result["status"], result["reason"] = classify(
            trip, state, elapsed, args.timeout, breaker.findings and not args.is_gate, args.klass,
            breaker.report and not args.is_gate)
        if result["status"] == "PASS" and proc.returncode != 0:
            result["status"] = "INCONCLUSIVE"
            result["reason"] = "the attach client failed (exit %s)" % proc.returncode
    except NotRun as e:
        result["status"], result["reason"] = "NOT_RUN", str(e)
    except KeyboardInterrupt:
        result["status"], result["reason"] = "INCONCLUSIVE", "interrupted"
    except Exception as e:  # never let a wrapper defect look like success
        result["status"], result["reason"] = "INCONCLUSIVE", "wrapper error: %r" % e
    finally:
        if cid:  # containment first: it must not depend on any evidence write
            try:
                result["container_removed"] = remove_owned(owner)
            except Exception as e:
                result["container_removed"] = False
                result["reason"] += "; cleanup error %r" % e
            if not result["container_removed"]:
                downgrade(result, "CLEANUP UNVERIFIED for container " + cid[:12])
        close_client(proc, result, breaker)
        close_evidence(result, breaker, run_dir)
        finish(result, run_dir, block=not args.is_gate)
        if held:
            held.close()
    if breaker:
        append_marker(args.log_file, result)
    return result


def kill_tree(proc):
    """End the docker client and its build plugin; BuildKit cancels the build when they disconnect."""
    if os.name == "nt":
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)], capture_output=True, timeout=30)
    else:
        os.killpg(proc.pid, signal.SIGKILL)


def build_image(args):
    """Supervised 'docker build'. Creating or replacing an image always needs a named approval."""
    session = uuid.uuid4().hex[:12]
    evidence_root = Path(args.evidence_root).resolve()
    run_dir = new_run_dir(evidence_root, session, "image-build")
    result = {"status": "NOT_RUN", "reason": "", "session": session, "class": "image-build", "image": args.tag,
              "started": utcnow(), "evidence_dir": str(run_dir), "approved_by": args.approved_by,
              "justification": args.justification}
    proc = breaker = held = job = None
    try:
        if not args.approved_by.strip() or not args.justification.strip():
            raise NotRun("image builds need --approved-by and --justification")
        dockerfile, context = Path(args.dockerfile).resolve(), Path(args.context).resolve()
        if not dockerfile.is_file() or not context.is_dir():
            raise NotRun("Dockerfile or context not found")
        if ":" not in args.tag:
            raise NotRun("give an explicit tag")
        timeout = IMAGE_BUILD_TIMEOUT if args.timeout is None else args.timeout
        if not 0 < timeout <= MAX_TIMEOUT:
            raise NotRun("timeout must be 1..%d s" % MAX_TIMEOUT)
        held = lease("tag-" + hashlib.sha256(args.tag.encode()).hexdigest()[:16],
                     "another build of this tag is in progress")
        rc, label = docker("image", "inspect", "--format",
                           '{{index .Config.Labels "omnilaunch.safe.image"}}', args.tag)
        if rc != 0 and (rc is None or "no such image" not in label.lower()):
            raise NotRun("cannot determine whether %s already exists: %s" % (args.tag, label[-200:]))
        if (args.tag.startswith(PROTECTED_IMAGES) or (rc == 0 and label != "1")) and not args.replace_protected:
            raise NotRun("%s is protected or was not built by this wrapper; it is not overwritten" % args.tag)
        result["signature"] = signature(hashlib.sha256(dockerfile.read_bytes()).hexdigest(),
                                        [args.tag], "image-build")
        check_block(result["signature"])
        extra = {"context": str(context)}
        if args.log_file:
            Path(args.log_file).parent.mkdir(parents=True, exist_ok=True)
            extra["log_file"] = str(Path(args.log_file).resolve().parent)
        result["preflight"] = preflight(PROBE_IMAGE, evidence_root, extra, session, MIN_START_GB, "build")
        command = [docker_bin(), "build", "--progress=plain", "--pull=false",
                   "--label", "omnilaunch.safe.image=1", "--label", "omnilaunch.session=" + session,
                   "--tag", args.tag, "--file", str(dockerfile), str(context)]
        result["command"] = command[1:]
        breaker = OutputBreaker(run_dir / "output.log", 20 * 1024 * 1024, args.echo, args.log_file)
        proc, job = spawn_contained(command)
        lowest = result["lowest_free_gb"] = dict(result["preflight"]["free_gb"])
        trip, elapsed = supervise(
            proc, breaker, result["preflight"]["storage_paths"], MIN_RUN_GB, 2.0, timeout,
            health=lambda: docker("version", "--format", "{{.Server.Version}}", timeout=15)[0] == 0,
            kill=lambda: kill_tree(proc), lowest=lowest)
        result["elapsed_s"] = round(elapsed, 2)
        if trip:
            result["status"], result["reason"] = trip
        elif proc.returncode != 0:
            result["status"], result["reason"] = "FAIL", "docker build exit code %s" % proc.returncode
        else:
            result["image_id"] = image_id(args.tag)
            result["status"], result["reason"] = "PASS", "image built"
    except NotRun as e:
        result["status"], result["reason"] = "NOT_RUN", str(e)
    except KeyboardInterrupt:
        result["status"], result["reason"] = "INCONCLUSIVE", "interrupted"
    except Exception as e:
        result["status"], result["reason"] = "INCONCLUSIVE", "wrapper error: %r" % e
    finally:
        if proc:
            try:
                if proc.poll() is None:
                    kill_tree(proc)
            except Exception as e:
                downgrade(result, "build client cleanup failed: %r" % e)
            finally:
                release_job(job)  # ends any helper that outlived the client
        close_client(proc, result, breaker)
        close_evidence(result, breaker, run_dir)
        finish(result, run_dir, block=True)
        if held:
            held.close()
    if breaker:
        append_marker(args.log_file, result)
    return result


def reclaim(name, justification, approved_by):
    """Remove a stopped, wrapper-labelled container whose deadline passed (a killed wrapper's leftover)."""
    rc, out = docker("inspect", "--format", "{{json .}}", name)
    if rc != 0:
        raise NotRun("no such container")
    info = json.loads(out)
    labels = info["Config"]["Labels"] or {}
    if labels.get(LABEL) != "1":
        raise NotRun("not a wrapper container; it is not removed")
    if not approved_by.strip() or not justification.strip():
        raise NotRun("reclaim may remove another session's leftover and needs --approved-by and --justification")
    deadline = labels.get("omnilaunch.deadline", "")
    if info["State"]["Running"] or not deadline.isdigit() or time.time() <= int(deadline):
        raise NotRun("container is running, has no deadline, or its deadline has not passed")
    record = state_dir() / "reclaimed"
    record.mkdir(parents=True, exist_ok=True)
    (record / (info["Id"][:12] + ".json")).write_text(json.dumps(
        {"name": name, "id": info["Id"], "labels": labels, "state": info["State"],
         "justification": justification, "approved_by": approved_by, "utc": utcnow()}, indent=2))
    rc, out = docker("rm", info["Id"], timeout=60)
    if rc != 0:
        raise NotRun("removal failed: " + out[-200:])
    print("removed stale container", name)


# ---------------------------------------------------------------- gate

GATE_RUNS = 20
DEFECT_EXITS = {"address": (1,), "undefined": (1,), "thread": (66,), "leak": (1, 23)}
GATE_LIBS = {"address": "libasan.so", "undefined": "libubsan.so", "thread": "libtsan.so", "leak": "liblsan.so"}
GATE_CLANG_LIBS = {"address": "libclang_rt.asan-x86_64", "undefined": "libclang_rt.ubsan_standalone-x86_64",
                   "thread": "libclang_rt.tsan-x86_64", "leak": "libclang_rt.lsan-x86_64"}
THREAD_HEAD = "#include <thread>\n"
# name: (trivial correct, defective, correct counterpart of the defect, expected report)
GATE_SOURCES = {
    "address": (
        THREAD_HEAD + "int main(){int v=0;std::thread t([&v]{v=1;});t.join();return v-1;}",
        "#include <cstdlib>\nint main(){volatile char* p=(char*)std::malloc(8);p[0]=1;std::free((void*)p);return p[0];}",
        "#include <cstdlib>\nint main(){volatile char* p=(char*)std::malloc(8);p[0]=0;int r=p[0];std::free((void*)p);return r;}",
        "ERROR: AddressSanitizer: heap-use-after-free"),
    "undefined": (
        THREAD_HEAD + "int main(){int v=0;std::thread t([&v]{v=1;});t.join();return v-1;}",
        "int main(int c,char**){volatile int x=2147483647;int y=x+c;return y==0;}",
        "int main(int c,char**){volatile int x=100;int y=x+c;return y!=100+c;}",
        "runtime error: signed integer overflow"),
    "thread": (
        THREAD_HEAD + "int main(){int v=0;std::thread t([&v]{v=1;});t.join();return v-1;}",
        THREAD_HEAD + "int g;int main(){std::thread t([]{for(int i=0;i<10000;++i)g++;});"
                      "for(int i=0;i<10000;++i)g++;t.join();return 0;}",
        THREAD_HEAD + "#include <mutex>\nint g;std::mutex m;int main(){auto f=[]{for(int i=0;i<10000;++i)"
                      "{std::lock_guard<std::mutex> l(m);g++;}};std::thread t(f);f();t.join();return g!=20000;}",
        "WARNING: ThreadSanitizer: data race"),
    "leak": (
        THREAD_HEAD + "int main(){int v=0;std::thread t([&v]{v=1;});t.join();return v-1;}",
        "#include <cstdlib>\nvoid* volatile g;int main(){for(int i=0;i<100;++i)g=std::malloc(1234);g=nullptr;return 0;}",
        "#include <cstdlib>\nvoid* volatile g;int main(){for(int i=0;i<100;++i){g=std::malloc(1234);std::free(g);}return 0;}",
        "ERROR: LeakSanitizer: detected memory leaks"),
}


def gate_script(compiler, name, phase):
    source = GATE_SOURCES[name][("smoke", "positive", "negative").index(phase)]
    if "clang" in compiler:
        runtime = 'find "$(%s -print-resource-dir)" -name "%s*" | sort | head -1' % (compiler, GATE_CLANG_LIBS[name])
    else:
        runtime = 'readlink -f "$(%s -print-file-name=%s)"' % (compiler, GATE_LIBS[name])
    flags = "-std=c++17 -O1 -g -pthread -fno-omit-frame-pointer -fsanitize=" + name
    if name == "undefined":
        flags += " -fno-sanitize-recover=all"
    lines = ["set -u",
             'echo "arch=$(uname -m)"',
             'echo "kernel_release=$(uname -r)"',
             'echo "compiler=$(%s --version | head -1)"' % compiler,
             'echo "runtime=$(%s)"' % runtime,
             'echo "aslr_bits=$(cat /proc/sys/vm/mmap_rnd_bits 2>/dev/null || echo unavailable)"',
             "cat > /tmp/gate.cpp <<'GATE_EOF'", source, "GATE_EOF",
             "timeout -s KILL 60 %s %s /tmp/gate.cpp -o /tmp/gate || { echo gate-compile-failed; exit 90; }"
             % (compiler, flags)]
    if phase == "positive":
        lines += ["timeout -s KILL 30 /tmp/gate; rc=$?", 'echo "gate-defect rc=$rc"']
    else:
        runs = GATE_RUNS if phase == "smoke" else 1
        lines += ["i=1", "while [ $i -le %d ]; do" % runs,
                  "  timeout -s KILL 30 /tmp/gate; rc=$?", '  echo "gate-run $i rc=$rc"',
                  "  [ $rc -eq 0 ] || exit 91", "  i=$((i+1))", "done"]
    return "\n".join(lines + ["echo gate-complete", ""])


def publish(path, record):
    temporary = path.with_suffix(".tmp")
    temporary.write_text(json.dumps(record, indent=2))
    os.replace(temporary, path)


def gate_phase(args, name, phase):
    run = base_parser().parse_args(
        ["run", "--class", "sanitizer", "--image", args.image, "--evidence-root", args.evidence_root,
         "--sanitizers", name, "--compiler", args.compiler, "--max-output-mb", "1", "--entrypoint", "sh"])
    run.command, run.is_gate = ["-c", gate_script(args.compiler, name, phase)], True
    res = execute(run)
    out = Path(res["evidence_dir"], "output.log")
    text = out.read_text("utf-8", "replace") if out.exists() else ""
    completed = res["status"] == "PASS" and "gate-complete" in text
    reported = re.search(r"Sanitizer|runtime error", text)
    problem = None
    if completed and phase == "smoke" and len(re.findall(r"^gate-run \d+ rc=0$", text, re.M)) != GATE_RUNS:
        problem = "fewer successful runs than requested"
    if completed and phase == "smoke" and reported:
        problem = "a correct program produced a sanitizer report"
    if completed and phase == "positive":
        m = re.search(r"^gate-defect rc=(\d+)$", text, re.M)
        if not m or int(m.group(1)) not in DEFECT_EXITS[name] or GATE_SOURCES[name][3] not in text:
            problem = "the known defect was not detected"
    if completed and phase == "negative" and reported:
        problem = "a correct program produced a sanitizer report"
    if completed and not problem:
        status = "PASS"
    elif problem or res["status"] in ("FAIL", "TIMEOUT", "ABORTED_OUTPUT_FLOOD"):
        status = "BLOCKED_ENV"  # a trivial program with a known answer misbehaved
    elif res["status"] == "PASS":
        status = "INCONCLUSIVE"
    else:
        status = res["status"]
    return {"status": status, "run_status": res["status"], "reason": problem or res["reason"],
            "defect_exit": (re.findall(r"^gate-defect rc=(\d+)$", text, re.M) or [None])[0],
            "runs_passed": len(re.findall(r"^gate-run \d+ rc=0$", text, re.M)),
            "deadlysignal_seen": text.count("DEADLYSIGNAL"),
            "facts": dict(re.findall(r"^(arch|kernel_release|compiler|runtime|aslr_bits)=(.*)$", text, re.M)),
            "evidence_dir": res["evidence_dir"]}


def gate(args):
    """20 trivial runs, one known defect, one correct counterpart; stop at the first failure."""
    names = args.sanitizers.split(",")
    if any(n not in GATE_SOURCES for n in names):
        raise NotRun("unknown sanitizer; choose from " + ",".join(GATE_SOURCES))
    if not re.fullmatch(r"(g\+\+|clang\+\+)(-\d+)?", args.compiler):
        raise NotRun("compiler must be g++ or clang++, optionally versioned")
    args.evidence_root = str(Path(args.evidence_root).resolve())
    ident = image_id(args.image)
    args.image = ident  # every phase runs exactly the image the record is keyed on
    held = lease("gate", "another compatibility gate is running")
    path = gate_path(ident)
    path.parent.mkdir(parents=True, exist_ok=True)
    record = json.loads(path.read_text()) if path.exists() else {}
    record.update(image=args.image_name, image_id=ident)
    results = record.setdefault("results", {})
    rc, info = docker("info", "--format", "{{.ID}} {{.KernelVersion}} {{.Architecture}}")
    if rc != 0:
        raise NotRun("Docker Engine unavailable")
    daemon, kernel, daemon_arch = info.split(" ")
    if record.get("daemon_id") != daemon:
        results.clear()  # results of another daemon are discarded, never relabelled
    record["daemon_id"] = daemon
    record["host_arch"], record["daemon_arch"] = platform.machine(), daemon_arch
    worst = "PASS"
    for name in names:
        key = "%s:%s" % (args.compiler, name)
        previous = results.get(key)
        if previous and previous["status"] != "PASS" and previous["kernel"] == kernel and not args.justification:
            print("gate %s: %s (recorded %s); not repeated without --justification"
                  % (key, previous["status"], previous["utc"]))
            worst = previous["status"]
            continue
        results[key] = {"status": "PENDING", "kernel": kernel, "utc": utcnow(), "epoch": time.time()}
        publish(path, record)  # an older PASS is not admissible while revalidating
        entry = {"status": "PASS", "kernel": kernel, "runs_requested": GATE_RUNS, "phases": {}}
        for phase in ("smoke", "positive", "negative"):
            outcome = entry["phases"][phase] = gate_phase(args, name, phase)
            if outcome["status"] != "PASS":
                entry["status"] = outcome["status"]
                entry["reason"] = "%s: %s" % (phase, outcome["reason"])
                break
        entry.update(utc=utcnow(), epoch=time.time(), justification=args.justification)
        if entry["status"] != "NOT_RUN":
            results[key] = entry
        elif previous:
            results[key] = previous
        else:
            del results[key]
        publish(path, record)
        smoke = entry["phases"]["smoke"]["runs_passed"]
        print("gate %s: %s (smoke %d/%d; phases %s) %s"
              % (key, entry["status"], smoke, GATE_RUNS, ",".join(entry["phases"]), entry.get("reason", "")),
              flush=True)
        if entry["status"] != "PASS":
            worst = entry["status"]
            if entry["status"] in ("NOT_RUN", "ABORTED_STORAGE_GUARD", "INCONCLUSIVE"):
                break
    print("gate record:", path)
    held.close()
    return EXIT[worst]


# ---------------------------------------------------------------- CLI

def base_parser():
    root = Path(__file__).resolve().parents[2] / ".logs" / "safety"
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    for name in ("run", "preflight", "gate", "unblock", "image-build", "reclaim"):
        s = sub.add_parser(name)
        s.add_argument("--evidence-root", default=str(root))
        if name in ("run", "preflight", "gate"):
            s.add_argument("--image", default=BUILD_IMAGE)
        if name in ("run", "gate"):
            s.add_argument("--compiler", default="g++")
        if name == "reclaim":
            s.add_argument("container")
            s.add_argument("--justification", required=True)
            s.add_argument("--approved-by", required=True)
        if name == "image-build":
            s.add_argument("--tag", required=True)
            s.add_argument("--dockerfile", required=True)
            s.add_argument("--context", required=True)
            s.add_argument("--approved-by", required=True, help="who authorized building this image")
            s.add_argument("--justification", required=True)
            s.add_argument("--replace-protected", action="store_true")
            s.add_argument("--timeout", type=int)
            s.add_argument("--log-file")
            s.add_argument("--echo", action="store_true")
        if name == "gate":
            s.add_argument("--sanitizers", default="address,undefined,thread,leak")
            s.add_argument("--justification")
        if name == "unblock":
            s.add_argument("signature")
            s.add_argument("--justification", required=True, help="diagnosis that makes a new run reasonable")
        if name == "run":
            s.add_argument("--class", dest="klass", choices=CLASSES, required=True)
            s.add_argument("--mount", action="append", default=[], help="host:container[:ro|rw]")
            s.add_argument("--volume", action="append", default=[], help="name:container[:ro]")
            s.add_argument("--env", action="append", default=[])
            s.add_argument("--workdir")
            s.add_argument("--entrypoint")
            s.add_argument("--network", choices=("none", "bridge"), default="none")
            s.add_argument("--sanitizers")
            s.add_argument("--timeout", type=int)
            s.add_argument("--max-output-mb", type=int)
            s.add_argument("--min-start-gb", type=float, default=MIN_START_GB)
            s.add_argument("--min-run-gb", type=float, default=MIN_RUN_GB)
            s.add_argument("--monitor-interval", type=float, default=2.0)
            s.add_argument("--justification")
            s.add_argument("--approved-by")
            s.add_argument("--session")
            s.add_argument("--log-file")
            s.add_argument("--echo", action="store_true", help="stream bounded output to stdout")
            s.add_argument("--dry-run", action="store_true")
            s.set_defaults(is_gate=False)
    return p


def drop_console():
    """Point a broken stdout at the null device, so interpreter shutdown cannot alter the exit code."""
    try:
        null = os.open(os.devnull, os.O_WRONLY)
        os.dup2(null, sys.stdout.fileno())
        os.close(null)
    except (OSError, ValueError):
        pass


def say(text):
    """Console output is a courtesy: a closed or broken console must not change a result."""
    try:
        sys.stdout.buffer.write((text + "\n").encode("utf-8", "replace"))
        sys.stdout.flush()
    except (OSError, ValueError):
        drop_console()


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    command = []
    if "--" in argv:
        i = argv.index("--")
        argv, command = argv[:i], argv[i + 1:]
    args = base_parser().parse_args(argv)
    if threading.current_thread() is threading.main_thread():
        def interrupt(*_):
            raise KeyboardInterrupt
        for sig in ("SIGTERM", "SIGBREAK"):  # run the cleanup path, not an abrupt exit
            if hasattr(signal, sig):
                signal.signal(getattr(signal, sig), interrupt)
    try:
        if args.cmd == "gate":
            args.image_name = args.image
            return gate(args)
        if args.cmd == "unblock":
            if not re.fullmatch(r"[0-9a-f]{16}", args.signature):
                raise NotRun("signature must be 16 hex characters")
            marker = state_dir() / "blocked" / (args.signature + ".json")
            if not marker.exists():
                raise NotRun("no such block")
            data = json.loads(marker.read_text())
            data.update(cleared=utcnow(), justification=args.justification)
            marker.with_suffix(".cleared-%d" % time.time()).write_text(json.dumps(data, indent=2))
            marker.unlink()
            print("unblocked", args.signature)
            return 0
        if args.cmd == "reclaim":
            reclaim(args.container, args.justification, args.approved_by)
            return 0
        if args.cmd == "image-build":
            result = build_image(args)
            if not args.echo:
                tail = Path(result["evidence_dir"], "tail.log")
                if tail.exists():
                    say(tail.read_bytes().decode("utf-8", "replace")[-3000:])
            say("RESULT %s: %s\nevidence: %s" % (result["status"], result["reason"], result["evidence_dir"]))
            return EXIT[result["status"]]
        if args.cmd == "preflight":
            session = uuid.uuid4().hex[:12]
            Path(args.evidence_root).mkdir(parents=True, exist_ok=True)
            print(json.dumps(preflight(args.image, Path(args.evidence_root).resolve(), {}, session,
                                       MIN_START_GB, "test"), indent=2))
            return 0
        args.command = command
        if args.dry_run or os.environ.get("OMNILAUNCH_SAFETY_DRY_RUN") == "1":
            validate(args)
            print("DRY RUN (NOT_RUN):", json.dumps(create_args(args, "omnilaunch-safe-dry-run", "dryrun")))
            return EXIT["NOT_RUN"]
        result = execute(args)
    except NotRun as e:
        print("RESULT NOT_RUN:", e)
        return EXIT["NOT_RUN"]
    if not args.echo:
        tail = Path(result["evidence_dir"], "tail.log")
        if tail.exists():
            lines = tail.read_bytes().decode("utf-8", "replace").splitlines()[-40:]
            say("\n".join(x[:300] for x in lines))
    say("RESULT %s: %s\nevidence: %s" % (result["status"], result["reason"], result["evidence_dir"]))
    return EXIT[result["status"]]


if __name__ == "__main__":
    sys.exit(main())
