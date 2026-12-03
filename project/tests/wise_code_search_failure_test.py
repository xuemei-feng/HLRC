import pathlib
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as directory:
    output = pathlib.Path(directory) / "coefficients.json"
    result = subprocess.run(
        [sys.argv[1], "--seed", "1", "--max-candidates", "0", "--output", str(output)],
        text=True, capture_output=True, check=False)
    assert result.returncode != 0
    assert "NO VERIFIED COEFFICIENTS" in result.stdout + result.stderr
    assert not output.exists()
