"""The second reader reads the container part of the conformance corpus (spec/conformance/container/)."""
import glob
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
CONF = os.path.join(HERE, "..", "..", "spec", "conformance")
import container  # noqa: E402
from reader import CcfError  # noqa: E402


def check(name):
    side = json.load(open(f"{CONF}/container/{name}.json"))
    c = container.Container(open(f"{CONF}/container/{name}.ccfc", "rb").read())
    problems = []
    if c.slots != side["slot_count"]:
        problems.append(f"{c.slots} slots, expected {side['slot_count']}")
    for k in range(c.slots):
        want = side["slots"].get(str(k), {"state": "empty"})
        state = c.slot(k)[0]
        if state != want["state"]:
            problems.append(f"slot {k}: {state}, expected {want['state']}")
        if state == "filled" and c.segment(k) != open(f"{CONF}/{want['file']}.ccf", "rb").read():
            problems.append(f"slot {k}: the segment differs from {want['file']}.ccf")
    try:
        report, verify = c.verify(), "ok"
    except CcfError:
        report, verify = None, "refused"
    if verify != side["verify"] or report != side["report"]:
        problems.append(f"verification: {verify} {report}, expected {side['verify']} {side['report']}")
    return problems


if __name__ == "__main__":
    bad = 0
    for path in sorted(glob.glob(f"{CONF}/container/*.ccfc")):
        name = os.path.basename(path)[:-5]
        problems = check(name)
        bad += bool(problems)
        print(name, "FAIL " + "; ".join(problems) if problems else "PASS")
    sys.exit(1 if bad else 0)
