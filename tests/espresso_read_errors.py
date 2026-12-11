import subprocess
import sys


cases = [
    (".i -1\n", "binary input count exceeds"),
    (".i 2147483647\n", "binary input count exceeds"),
    (".i 1\n.o 2147483647\n", "cube size exceeds"),
    (".i 1\n.o 0\n", "output count must be positive"),
    (".mv 2147483647 0\n", "num_vars"),
    (".mv 2 0 -2147483648 1\n", "cube size exceeds"),
    (".i 2\n.o 1\n.pair -1\n", "pair count exceeds"),
    (".i 2\n.o 1\n.label var=99 A\n", "label variable is outside"),
    (".mv 2 0 -2 1\n" + "x" * 256 + " 1\n", "PLA token is too long"),
]
for text, diagnostic in cases:
    result = subprocess.run([sys.argv[1], text], capture_output=True,
                            text=True, timeout=10)
    assert result.returncode == 1, result
    assert diagnostic in result.stderr, result
    assert "Sanitizer" not in result.stderr, result
