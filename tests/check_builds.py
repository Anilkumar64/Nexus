"""Exercise the documented terminal and VS Code builds in a disposable clone."""

import json
from pathlib import Path
import shutil
import subprocess
import tempfile


def check_build(repo, build_type):
    preset = build_type.lower()
    command = f"cmake --preset {preset} && cmake --build --preset {preset}"
    tasks = json.loads((repo / ".vscode/tasks.json").read_text())["tasks"]
    commands = {task["label"]: task.get("command") for task in tasks}
    documented = (repo / "README.md").read_text().splitlines()
    if commands.get(f"NEXUS {build_type}") != command or command not in documented:
        raise SystemExit(f"{build_type} command differs between VS Code, README and test")

    subprocess.run(["sh", "-c", command], cwd=repo, check=True)
    build = repo / "build" / preset
    cache = (build / "CMakeCache.txt").read_text().splitlines()
    if f"CMAKE_BUILD_TYPE:STRING={build_type}" not in cache:
        raise SystemExit(f"Unexpected build type for {preset}")

    # check_output also fails if the executable exits with a nonzero status.
    output = subprocess.check_output([build / "nexus-core"], text=True)
    version = next(
        line.split("=", 1)[1] for line in cache
        if line.startswith("CMAKE_PROJECT_VERSION:")
    )
    if not version or output != f"nexus-core {version}\n":
        raise SystemExit(f"Unexpected {build_type} output: {output!r}")
    print(f"PASS {build_type} printed {output.strip()}", flush=True)


def check_missing_compiler(repo):
    # A new cache forces CMake to look for the compiler again.
    result = subprocess.run(
        [
            "cmake", "--preset", "debug", "-B", "build/missing",
            f"-DCMAKE_CXX_COMPILER={repo}/missing-c++",
        ],
        cwd=repo,
        capture_output=True,
        text=True,
    )
    expected = ["missing-c++", "CMAKE_CXX_COMPILER"]
    if result.returncode == 0 or not all(word in result.stderr for word in expected):
        raise SystemExit(f"Expected a missing compiler diagnostic.\n{result.stderr}")
    print("PASS CMake identified the missing compiler and its configuration setting")


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory() as tmp:
        repo = Path(tmp) / "nexus"
        subprocess.run(["git", "clone", "--quiet", "--no-local", root, repo], check=True)
        check_build(repo, "Debug")
        check_build(repo, "Release")
        shutil.rmtree(repo / "build/debug")
        check_build(repo, "Debug")
        check_missing_compiler(repo)
