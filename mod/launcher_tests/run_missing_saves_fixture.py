"""Missing save folder: --allow-missing-source-saves of the launcher, on fixtures.

A player without any save yet has no save folder. With the option, its
absence is accepted and its appearance during the session is a change;
without the option the launcher still refuses, as before.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time


def check(value, message):
    if not value:
        raise AssertionError(message)


def run(args, root, name, *, create_saves=False, saves_present=False,
        option=None):
    private = root / name
    private.mkdir()
    source = root / (name + "-source")
    source.mkdir()
    saves = source / "saves"
    if saves_present:
        saves.mkdir()
        (saves / "canary.bin").write_bytes(b"abc")
    pid_file = private / "pid.json"
    resume_file = private / "resume"
    report_file = private / "report.json"
    command = [str(args.launcher), "--exe", str(args.witness.resolve()),
               "--dll", str(args.dll.resolve()),
               "--source-documents", str(source.resolve()),
               "--private-documents", str(private.resolve()),
               "--source-saves", str(saves.resolve()),
               "--log", str((private / "observer.log").resolve()),
               "--report", str(report_file.resolve()),
               "--pid-file", str(pid_file.resolve()),
               "--resume-file", str(resume_file.resolve()),
               "--max-seconds", "5", "--session-mode", "play"]
    if option is not None:
        command += ["--allow-missing-source-saves", option]
    env = dict(os.environ, TDUR_LAUNCH_FIXTURE_MODE="play",
               TDUR_RETAIL_EXECUTABLE_VERIFIED="1")
    process = subprocess.Popen(command, env=env, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True)
    try:
        until = time.monotonic() + 10
        while not pid_file.exists():
            if process.poll() is not None:
                stdout, stderr = process.communicate()
                return process.returncode, stdout + stderr, None
            check(time.monotonic() < until, name + ": no suspended PID")
            time.sleep(0.025)
        resume_file.write_text("fixture registration complete\n",
                               encoding="ascii")
        if create_saves:
            # Another process creates the original save folder while the
            # witness sleeps in its play mode (1.4 s).
            saves.mkdir()
        stdout, stderr = process.communicate(timeout=20)
        report = (json.loads(report_file.read_text(encoding="utf-8"))
                  if report_file.exists() else None)
        return process.returncode, stdout + stderr, report
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=5)


def main():
    parser = argparse.ArgumentParser()
    for name in ("launcher", "witness", "dll", "work-root"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    root = args.work_root / str(time.time_ns())
    root.mkdir(parents=True)

    code, output, report = run(args, root, "absent-refused")
    check(code == 2 and "Unsafe or unavailable diagnostic paths" in output
          and report is None,
          "absent save folder accepted without the option: " + output)

    code, output, report = run(args, root, "flag-invalid", option="yes")
    check(code == 2 and "Missing saves flag must be 1" in output,
          "invalid flag accepted: " + output)

    code, output, report = run(args, root, "absent-accepted", option="1")
    check(code == 0 and report is not None, "absent folder refused: " + output)
    check(report["source_saves_unchanged"] is True and
          report["locked_save_files"] == 0 and
          report["source_saves_present_at_start"] is False and
          report["exit_code"] == 37,
          "absent folder report differs: " + json.dumps(report))

    code, output, report = run(args, root, "absent-appeared", option="1",
                               create_saves=True)
    check(code == 3 and report is not None and
          report["source_saves_unchanged"] is False,
          "a save folder created during the session was not reported: "
          + output)

    code, output, report = run(args, root, "present", option="1",
                               saves_present=True)
    digest = hashlib.sha256(b"abc").hexdigest()
    check(code == 0 and report is not None and
          report["source_saves_unchanged"] is True and
          report["locked_save_files"] == 1 and
          report["source_saves_present_at_start"] is True and
          report["save_sha256_before"] == {"canary.bin": digest},
          "present folder with the option differs: " + output)
    print("PASS missing saves: refused without the option, accepted absent, "
          "appearance reported, present folder locked as before")


if __name__ == "__main__":
    main()
