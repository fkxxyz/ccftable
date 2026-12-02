import sys
from pathlib import Path

# Tests run against the source tree; an installed package is used when this path holds none.
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
