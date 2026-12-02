import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
CONF = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'spec', 'conformance')
import sys, json, hashlib, glob, os
import numpy as np
import reader

def check(name):
    side = json.load(open(f"{CONF}/{name}.json"))
    f = reader.open_file(f"{CONF}/{name}.ccf")
    res = f.read()
    ok = True
    for col in side["columns"]:
        st, val = res[col["name"]]
        a = hashlib.sha256(st.astype("<i8").tobytes()).hexdigest() == col["stored_sha256"]
        b = hashlib.sha256(val.astype("<f8" if col["value_type"] == "f8" else "<i8").tobytes()).hexdigest() == col["value_sha256"]
        print(f"  {name}.{col['name']}: stored {'ok' if a else 'FAIL'} value {'ok' if b else 'FAIL'}")
        ok &= a and b
    return ok

if __name__ == "__main__":
    names = sorted(os.path.basename(p)[:-4] for p in glob.glob(f"{CONF}/*.ccf"))
    for n in names:
        try:
            print(n, "PASS" if check(n) else "FAIL")
        except reader.CcfError as e:
            print(n, "ERROR", e)
