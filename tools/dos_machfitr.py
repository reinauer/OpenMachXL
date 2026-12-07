#!/usr/bin/env python3
"""Run the unmodified DOS MACHFITR on PLA files as a development reference.

Every PLA is fitted in one DOSBox-X session, as MACHFITR NAME.PLA [OPTION...]
in C:\\WORK, the way a compiler that writes MACHFITR PLAs invokes it. The
outputs of each run are copied to OUTPUT/<stem>/, with MACHFITR's screen
output in <stem>.OUT and a result.json summary. The fitter is not a backend:
tests compare the native fitter with saved results, not with DOS runs.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[1]


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def members(path):
    with ZipFile(path) as archive:
        result = {}
        for name in archive.namelist():
            if not re.fullmatch(r"[A-Za-z0-9_.-]+", name) or name in (".", ".."):
                raise ValueError(f"Unexpected archive path: {name!r}")
            result[name.upper()] = archive.read(name)
        return result


def dos_name(path):
    stem = path.stem.upper()
    if not re.fullmatch(r"[A-Z0-9_-]{1,8}", stem):
        raise ValueError(f"{path}: the stem must be a DOS 8.3 name")
    return stem


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pla", nargs="+", type=Path, help="PLA files with DOS 8.3 stems")
    parser.add_argument("--dos", type=Path, required=True, help="Directory with EXE-0/1/2.ZIP and DAT.ZIP")
    parser.add_argument("--output", type=Path, required=True, help="New results directory")
    parser.add_argument("--options", default="", help="MACHFITR options after the PLA name")
    parser.add_argument("--dosbox", default="dosbox-x")
    parser.add_argument("--timeout", type=int, default=1800)
    args = parser.parse_args()
    executable = shutil.which(args.dosbox)
    if executable is None:
        parser.error(f"{args.dosbox} not found")
    if any(c in args.options for c in "\r\n%|<>&"):
        parser.error("options cannot contain line breaks or shell characters")
    stems = [dos_name(p) for p in args.pla]
    if len(set(stems)) != len(stems):
        parser.error("PLA stems must be unique")
    args.output.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(prefix="dos-machfitr-") as tmp:
        root = Path(tmp)
        if any(c in str(root) for c in '\n\r"'):
            raise ValueError("Temporary path cannot contain a newline or double quote")
        exe, dat, work = root / "EXE", root / "DAT", root / "WORK"
        for directory in (exe, dat, work):
            directory.mkdir()
        # MACHFITR runs under the DOS extenders of the other archives.
        for archive in ("EXE-0.ZIP", "EXE-1.ZIP", "EXE-2.ZIP"):
            for name, data in members(args.dos / archive).items():
                (exe / name).write_bytes(data)
        for name, data in members(args.dos / "DAT.ZIP").items():
            (dat / name).write_bytes(data)
        lines = ["@echo off", "set MACHXL=C:\\", "set PATH=C:\\EXE;Z:\\", "c:", "cd \\WORK"]
        for path, stem in zip(args.pla, stems):
            (work / f"{stem}.PLA").write_bytes(path.read_bytes())
            lines.append(f"C:\\EXE\\MACHFITR.EXE {stem}.PLA {args.options} > {stem}.OUT".rstrip())
        lines += ["echo DONE > C:\\DONE.TXT", "exit", ""]
        (root / "RUN.BAT").write_bytes("\r\n".join(lines).encode("ascii"))
        config = ("[sdl]\noutput=surface\n[mixer]\nnosound=true\n[midi]\n"
                  "mpu401=none\nmididevice=none\n[cpu]\ncore=normal\ncycles=max\n"
                  "[dosbox]\nmemsize=32\n[autoexec]\n"
                  f'mount c "{root}"\nc:\nRUN.BAT\n')
        (root / "dosbox.conf").write_text(config)
        command = [executable, "-conf", str(root / "dosbox.conf"), "-defaultdir", str(root),
                   "-fastlaunch", "-nogui", "-nomenu"]
        env = {**os.environ, "SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}
        with (args.output / "host.log").open("wb") as log:
            process = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, env=env,
                                     timeout=args.timeout)
        completed = (root / "DONE.TXT").exists()
        summary = []
        for path, stem in zip(args.pla, stems):
            destination = args.output / stem.lower()
            destination.mkdir()
            outputs = {}
            for produced in sorted(work.glob(stem + ".*")):
                shutil.copyfile(produced, destination / produced.name)
                outputs[produced.name] = sha256(produced.read_bytes())
            screen = (work / f"{stem}.OUT").read_bytes().decode("cp437", "replace") \
                if (work / f"{stem}.OUT").exists() else ""
            result = {"pla": str(path), "pla_sha256": sha256(path.read_bytes()),
                      "options": args.options, "machfitr_sha256": sha256((exe / "MACHFITR.EXE").read_bytes()),
                      "fitting_successful": "Fitting successful" in screen,
                      "jedec": (work / f"{stem}.JED").exists(), "outputs": outputs}
            (destination / "result.json").write_text(json.dumps(result, indent=2) + "\n")
            summary.append({"stem": stem, "fitting_successful": result["fitting_successful"],
                            "jedec": result["jedec"]})
    report = {"host_returncode": process.returncode, "dos_batch_completed": completed, "runs": summary}
    (args.output / "summary.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    return 0 if completed else 1


if __name__ == "__main__":
    raise SystemExit(main())
