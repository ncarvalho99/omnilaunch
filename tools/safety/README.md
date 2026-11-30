# safe_run.py: bounded Docker execution

Run every build, test, sanitizer and preview container through this wrapper.
Python 3 (tested with 3.13 on Windows), standard library only. `run`, `preflight` and
`gate` never pull images; `image-build` fetches a missing `FROM` base and whatever the
Dockerfile downloads.

```text
python -B tools/safety/safe_run.py preflight
python -B tools/safety/safe_run.py gate --image <sanitizer image> --compiler g++-14 --sanitizers address,undefined
python -B tools/safety/safe_run.py run --class test --mount <repo>:/src:ro \
    --workdir /src --entrypoint sh -- -c '<script>'
python -B tools/safety/safe_run.py run --class sanitizer --sanitizers undefined \
    --mount <repo>:/src:ro --workdir /src --entrypoint sh -- -c '<script>'
python -B tools/safety/safe_run.py unblock <signature> --justification '<diagnosis>'
python -B tools/safety/safe_run.py reclaim <container> --justification '<why>' \
    --approved-by '<owner>'
python -B tools/safety/safe_run.py image-build --tag <name:tag> --dockerfile <file>     --context <dir> --approved-by '<owner>' --justification '<why>'
```

Classes: `smoke`, `test`, `suite`, `audit`, `sanitizer`, `sanitizer-suite`,
`build`. `run --help` lists every option. `--dry-run` (or
`OMNILAUNCH_SAFETY_DRY_RUN=1`) prints the container arguments and exits 6.
In Git Bash set `MSYS_NO_PATHCONV=1`.

Exit codes: 0 PASS, 1 FAIL, 2 BLOCKED_ENV, 3 TIMEOUT, 4 ABORTED_OUTPUT_FLOOD,
5 ABORTED_STORAGE_GUARD, 6 NOT_RUN, 7 INCONCLUSIVE.

Evidence goes to `.logs/safety/` (ignored by Git): `runs/<id>/result.json`,
`output.log` (capped), `head.log`, `tail.log`. Gate records, blocks of aborted
runs and reclaim records are machine-wide (`%LOCALAPPDATA%\omnilaunch-safety`,
or `~/.local/state/omnilaunch-safety`), so every session and checkout sees them.
Sanitizer runs use one fixed container name per Docker daemon as a mutex. Identical
runs, builds of one tag and compatibility gates are also serialized by file locks in
that directory. Only a local Docker endpoint and one identified VHDX are accepted. Secret values are never recorded; pass secrets as
`--env NAME`. The command line and container output are recorded, so never put a
secret in either.

Environment overrides: `OMNILAUNCH_DOCKER_VHDX` (the Docker `.vhdx` file when it
is not in the default location). For fixtures only:
`OMNILAUNCH_SAFETY_SIMULATE_FREE_FILE` (can only lower the free-space reading)
and `OMNILAUNCH_SAFETY_STATE_DIR`.

## What it does not guarantee

- **No disk quota.** Free space is sampled every 2 s and the run is aborted; many
  files, volumes or build cache can still grow between samples, and further if
  Docker stops answering. Only the per-file limit and Docker log rotation are hard
  limits. A maximum Docker disk size (a Docker Desktop setting) would be a hard one.
- **No external supervisor.** If the wrapper is killed, a container keeps its
  in-container timeout (which the workload can disable) and log rotation but loses
  storage monitoring. On Windows the image-build client tree dies with the wrapper;
  on other systems a build can keep running.
- **Declared sanitizers only.** The wrapper sees arguments, not what a script or a
  prebuilt binary does. An undeclared instrumented binary in another class skips the
  gate and the mutex; its reports still fail the run.
- Image builds publish the requested tag directly; an aborted build is not
  reconciled. Evidence directories have no retention limit.
- A single leftover VHDX, or a wrong `OMNILAUNCH_DOCKER_VHDX`, would be monitored
  instead of the active disk; nothing proves the daemon writes to it.
- Only identical runs are mutually exclusive; different runs can write the same
  bind mount, volume or log path. A console that stays open but is never read can
  stall output capture until the watchdog.
- A gate PASS is not re-checked against the compiler, runtime or ASLR setting at
  run time (image, daemon, kernel and age are). A suite that ignores a per-binary
  timeout can still pass.
- The routed PowerShell helpers still run a few Docker queries, and the preview
  scripts run Python fixture tools, outside the wrapper.
- It supervises only what it starts: not direct engine calls or host processes.
  Someone able to run it can also redirect its overrides or state directory.
