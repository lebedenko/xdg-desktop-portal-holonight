#!/usr/bin/env python3
"""Stage payload and exercise real D-Bus activation on a bus with no desktop services."""
import configparser
import os
from pathlib import Path
import subprocess
import shlex
import sys
import tempfile
import time


def main():
    build = Path(sys.argv[1]).resolve()
    tests = Path(sys.argv[2]).resolve()
    screenshot_enabled = len(sys.argv) > 3 and sys.argv[3] == "ON"
    access_enabled = len(sys.argv) > 4 and sys.argv[4] == "ON"
    with tempfile.TemporaryDirectory(prefix="portal-install-") as directory:
        stage = Path(directory)
        env = os.environ.copy()
        env["DESTDIR"] = str(stage)
        subprocess.run(["cmake", "--install", str(build)], env=env, check=True)
        services = list(stage.rglob("org.freedesktop.impl.portal.desktop.holonight.service"))
        descriptors = list(stage.rglob("holonight.portal"))
        assert len(services) == len(descriptors) == 1, "missing or duplicate activation payload"
        access_descriptors = list(stage.rglob("holonight-access.portal"))
        assert len(access_descriptors) == int(access_enabled), "unexpected Access payload"
        if access_enabled:
            assert access_descriptors[0].read_text().splitlines() == [
                "[portal]",
                "DBusName=org.freedesktop.impl.portal.desktop.holonight",
                "Interfaces=org.freedesktop.impl.portal.Access;",
            ]
        service = services[0]
        descriptor = descriptors[0]
        command = next(line.removeprefix("Exec=") for line in service.read_text().splitlines() if line.startswith("Exec="))
        executable = stage / shlex.split(command)[0].lstrip("/")
        assert executable.is_file(), "missing backend executable"
        unit_name = "xdg-desktop-portal-holonight.service"
        assert f"SystemdService={unit_name}" in service.read_text().splitlines()
        unit_path = service.parents[3] / "lib/systemd/user" / unit_name
        unit = configparser.ConfigParser(interpolation=None)
        unit.read(unit_path)
        assert unit["Unit"]["PartOf"] == unit["Unit"]["After"] == "graphical-session.target"
        assert unit["Service"]["Type"] == "dbus"
        assert unit["Service"]["BusName"] == "org.freedesktop.impl.portal.desktop.holonight"
        assert shlex.split(unit["Service"]["ExecStart"]) == shlex.split(command)
        interfaces = "Interfaces=org.freedesktop.impl.portal.FileChooser;org.freedesktop.impl.portal.AppChooser;org.freedesktop.impl.portal.Settings;"
        if screenshot_enabled:
            interfaces += "org.freedesktop.impl.portal.Screenshot;"
        assert interfaces in descriptor.read_text().splitlines()
        assert "Name=org.freedesktop.impl.portal.desktop.holonight" in service.read_text()
        # Keep a parent process so the fixture checks the SIGTERM exit status as well as bus name release.
        status = stage / "portal-exit-status"
        launcher = stage / "launch-portal.py"
        launcher.write_text(
            "from pathlib import Path\nimport subprocess\n"
            f"code = subprocess.call([{str(executable)!r}])\n"
            f"status = Path({str(status)!r})\n"
            "temporary = status.with_suffix('.tmp')\n"
            "temporary.write_text(str(code))\n"
            "temporary.replace(status)\n"
        )
        lines = service.read_text().splitlines()
        launch = shlex.join([sys.executable, str(launcher)])
        lines = [f"Exec={launch}" if line.startswith("Exec=") else line for line in lines]
        service.write_text("\n".join(lines) + "\n")
        config = stage / "bus.conf"
        config.write_text(f"""<busconfig>
<type>session</type><listen>unix:tmpdir=/tmp</listen><auth>EXTERNAL</auth>
<servicedir>{service.parent}</servicedir>
<policy context="default"><allow own="*"/><allow send_destination="*"/><allow eavesdrop="true"/></policy>
</busconfig>""")
        env.pop("DESTDIR", None)
        env["PORTAL_ACTIVATION_TEST"] = "1"
        # Each order gets a new broker-less session and no shell service is visible.
        for settings_first in (False, True):
            status.unlink(missing_ok=True)
            env.pop("PORTAL_SETTINGS_FIRST", None)
            if settings_first:
                env["PORTAL_SETTINGS_FIRST"] = "1"
            subprocess.run(["dbus-run-session", f"--config-file={config}", "--", str(tests), "activationRuntime"],
                           env=env, check=True, timeout=20)
            deadline = time.monotonic() + 3
            while not status.is_file() and time.monotonic() < deadline:
                time.sleep(0.02)
            assert status.read_text() == "0", "staged portal did not exit cleanly"


if __name__ == "__main__":
    main()
