# SPDX-License-Identifier: GPL-3.0-only
"""Host side of the disposable Wind build guest."""
import base64
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import uuid

LIMIT = 256 * 1024**2


def check(condition, message):
    if not condition:
        raise SystemExit(message)


def bounded(command):
    with subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL) as process:
        timer = threading.Timer(180, process.kill)
        timer.start()
        try:
            data = process.stdout.read(LIMIT * 4 // 3 + 1024)
            if len(data) >= LIMIT * 4 // 3 + 1024:
                process.kill()
                raise SystemExit("VM output limit exceeded")
            check(process.wait() == 0, "VM job failed")
            return data
        finally:
            timer.cancel()


def main(target, action, *operands):
    config = Path(os.environ["WNDPKG_VM_CONFIG"])
    check(config.is_absolute() and not config.is_symlink(), "Invalid VM configuration")
    profile = json.loads(config.read_text())[target]
    vbox = Path(profile["vbox"])
    check(vbox.is_absolute() and vbox.is_file(), "Missing VBoxManage")
    template = str(uuid.UUID(profile["template"]))
    snapshot = str(uuid.UUID(profile["snapshot"]))
    instance = "wndpkg-" + uuid.uuid4().hex

    def control(*args):
        return subprocess.check_output([vbox, *args], timeout=90, stdin=subprocess.DEVNULL)

    check(action in ("doctor", "build", "probe", "reader"), "Invalid action")
    request = dict(action=action, target=target)
    if action != "doctor":
        source = Path(operands[0]).resolve(strict=True)
        check(source.is_dir(), "Invalid source")
        if action == "build":
            request.update(system=operands[1], output=operands[2])
        else:
            probe = Path(operands[1]).resolve(strict=True)
            request.update(probe=probe.relative_to(source).as_posix(), args=operands[2:])
    payload = base64.urlsafe_b64encode(json.dumps(request).encode()).decode()
    with tempfile.TemporaryDirectory(prefix="wind-guest-") as directory:
        control("clonevm", template, "--snapshot", snapshot, "--name", instance,
                "--basefolder", directory, "--options", "link", "--register")
        try:
            control("modifyvm", instance, "--cpus", "2", "--memory", "4096",
                    "--clipboard-mode", "disabled", "--drag-and-drop", "disabled",
                    "--usb", "off", "--usbehci", "off", "--usbxhci", "off",
                    *(item for i in range(1, 9) for item in (f"--nic{i}", "none")))
            details = control("showvminfo", instance, "--machinereadable").decode()
            check("sharedfolder" not in details.lower() and 'VMState="poweroff"' in details,
                  "Expected a powered-off snapshot without shared folders")
            adapters = set()
            for line in details.splitlines():
                k, _, v = line.partition("=")
                if k.startswith("nic") and k[3:].isdigit():
                    check(v == '"none"', "Guest networking is enabled")
                    adapters.add(k)
                if re.fullmatch(r"(?:uart|lpt)\d+", k):
                    check(v == '"off"', "Guest port is enabled")
            check("nic1" in adapters, "Cannot verify VM adapters")
            if action != "doctor":
                control("sharedfolder", "add", instance, "--name", "source",
                        "--hostpath", source, "--readonly", "--automount")
            control("startvm", instance, "--type", "headless")
            control("guestcontrol", instance, "waitrunlevel", "--runlevel", "userland", "--timeout", "80000")
            data = bounded([vbox, "guestcontrol", instance, "run", "--exe", profile["python"],
                            "--username", "windbuild", "--wait-stdout", "--timeout", "150000",
                            "--", profile["python"], "-I", profile["agent"], payload])
        finally:
            try:
                control("controlvm", instance, "poweroff")
            finally:
                control("unregistervm", instance, "--delete")
    parts = data.splitlines()
    pair = action == "build" and request["output"].endswith(".dll")
    check(len(parts) == (2 if pair else 1), "Invalid VM output")
    result = base64.b64decode(parts[0], validate=True)
    check(0 < len(result) <= LIMIT, "Empty or oversized VM result")
    if action in ("doctor", "probe"):
        check(result == b"1", "Invalid VM probe")
    if pair:
        archive = base64.b64decode(parts[1], validate=True)
        check(archive.startswith(b"!<arch>\n"), "Invalid import archive")
        with (Path(operands[3]) / "import").open("xb") as out:
            out.write(archive)
    sys.stdout.buffer.write(result)


if __name__ == "__main__":
    main(*sys.argv[1:])
