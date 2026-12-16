"""Execute every NOVA example fenced in the language specification."""

import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SPEC = ROOT / (sys.argv[2] if len(sys.argv) > 2 else "docs/spec-v0.4.2.md")
BIN = sys.argv[1] if len(sys.argv) > 1 else "./nova_asan"
EXAMPLE_PATTERN = re.compile(r"```nova\s*\n(.*?)\n```", re.DOTALL)
HELPER_SOURCE = "make double(x):\n    return x * 2\nconst SPEC_LIMIT = 7\n"


def main():
    examples = EXAMPLE_PATTERN.findall(SPEC.read_text(encoding="utf-8"))
    if not examples:
        print(f"No NOVA examples found in {SPEC}", file=sys.stderr)
        return 1

    failures = 0
    with tempfile.TemporaryDirectory(prefix="nova_spec_examples_") as temp_dir:
        directory = Path(temp_dir)
        (directory / "spec_helper.nova").write_text(HELPER_SOURCE, encoding="utf-8")
        for index, example in enumerate(examples, 1):
            script = directory / f"example_{index}.nova"
            script.write_text(example.strip() + "\n", encoding="utf-8")
            try:
                result = subprocess.run(
                    [BIN, str(script)],
                    cwd=ROOT,
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    timeout=15,
                )
            except subprocess.TimeoutExpired:
                result = None

            if result is None or result.returncode != 0:
                failures += 1
                if result is None:
                    detail = "timed out"
                else:
                    detail = result.stderr.strip() or result.stdout.strip()
                print(f"FAIL spec example {index}: {detail[:500]}")
            else:
                print(f"PASS spec example {index}")

    print(f"\n{len(examples) - failures}/{len(examples)} specification examples passed")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())