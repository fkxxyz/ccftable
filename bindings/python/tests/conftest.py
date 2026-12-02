import os
import sys
from pathlib import Path

# Tests run against the source tree (with CCF_LIBRARY naming a built library); with CCF_TEST_INSTALLED set they run against
# the installed package, which is what a wheel test wants.
if not os.environ.get("CCF_TEST_INSTALLED"):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
