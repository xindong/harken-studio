"""Forward the decoder compile and match Ninja's configured /showIncludes prefix."""
from pathlib import Path
import subprocess
import sys

clang_cl, prefix_file, _configured_compiler, *arguments = sys.argv[1:]
result = subprocess.run([clang_cl, *arguments], stdout=subprocess.PIPE)
# MSVC builds can configure Ninja with a localized prefix. clang-cl reports
# dependencies in English. Keep the whitespace before the path for Ninja.
prefix = Path(prefix_file).read_bytes()
for line in result.stdout.splitlines(keepends=True):
    if line.startswith(b"Note: including file:"):
        line = prefix + line[len(b"Note: including file:"):]
    sys.stdout.buffer.write(line)
sys.exit(result.returncode)
