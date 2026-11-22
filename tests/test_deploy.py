"""Run deployment scripts against isolated fixtures, never /opt/vehicle or a board."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def main():
    project = Path(sys.argv[1]).resolve()
    fixture = Path(sys.argv[2]).resolve()
    with tempfile.TemporaryDirectory(prefix="vehicle-deploy-review-") as directory:
        root = Path(directory).resolve()
        check(root.is_relative_to(Path(tempfile.gettempdir()).resolve()), "fixture must be temporary")
        (root / "bin").mkdir()
        (root / "run").mkdir()
        # Only paths are substituted in test copies; the control logic is the production script.
        for name in ("run.sh", "stop.sh"):
            source = (project / "deploy" / name).read_text(encoding="utf-8")
            copied = root / name
            copied.write_text(source.replace("/opt/vehicle", str(root)), encoding="utf-8")
            subprocess.run(["/bin/sh", "-n", str(copied)], check=True)

        result = subprocess.run(["/bin/sh", str(root / "run.sh")], capture_output=True, text=True, timeout=5)
        check(result.returncode == 1 and "missing or not executable" in result.stderr,
              "missing UI must produce a terminal diagnostic")
        check((root / "config").is_dir() and (root / "media").is_dir(), "run prepares directories")
        executable = root / "bin" / "vehicle_ui"
        shutil.copy2(fixture, executable)
        executable.chmod(0o755)

        # A misleading argv[0] must not authorize stopping an unrelated executable.
        unrelated = subprocess.Popen([str(executable), "30"], executable="/bin/sleep")
        try:
            for mode in ("normal", "ignore"):
                marker = root / (mode + ".cleaned")
                process = subprocess.Popen([str(executable), mode, str(marker)],
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                try:
                    check(process.stdout.readline().strip() == "READY", "fixture must be ready")
                    (root / "run" / "vehicle_ui.lock").write_text(str(process.pid) + "\n")
                    (root / "run" / "aplay.pid").write_text(str(process.pid) + "\n")
                    result = subprocess.run(["/bin/sh", str(root / "stop.sh")],
                                            capture_output=True, text=True, timeout=12)
                    check(result.returncode == 0, "stop script failed: " + result.stderr)
                    status = process.wait(timeout=2)
                    if mode == "normal":
                        check(status == 0 and marker.read_text() == "cleaned\n", "normal cleanup was skipped")
                    else:
                        check(status == -9 and not marker.exists(), "unresponsive fixture was not killed")
                    check(unrelated.poll() is None, "unrelated process was stopped")
                    check(not (root / "run" / "vehicle_ui.lock").exists(), "stale UI lock")
                    check(not (root / "run" / "aplay.pid").exists(), "stale audio PID")
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait(timeout=2)
                    process.stdout.close()
                    process.stderr.close()
        finally:
            unrelated.terminate()
            unrelated.wait(timeout=2)
    print("PASS deploy: syntax, missing executable, graceful stop, kill timeout, unrelated PID protection")


if __name__ == "__main__":
    main()
