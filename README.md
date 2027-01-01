# NEXUS Core

NEXUS Core is the C++23 and Linux foundation for the NEXUS networking engine.

## Build and run

Use Linux with CMake 3.22 or newer, Ninja and a compiler with C++23 mode.
The initial build was tested with GCC 13.1 and Clang 14. Run these commands from the
repository root.

### Debug

```sh
cmake --preset debug && cmake --build --preset debug
./build/debug/nexus-core
```

### Release

```sh
cmake --preset release && cmake --build --preset release
./build/release/nexus-core
```

Both executables print `nexus-core` followed by the project version and exit
with status zero. Debug includes information for a debugger. Release enables
compiler optimizations.

### VS Code

Open the repository root in VS Code. Choose **Terminal → Run Task** and select
**NEXUS Debug** or **NEXUS Release**. **Ctrl+Shift+B** runs Debug by default.
The [tasks](.vscode/tasks.json) run the same command lines shown above.
Use the corresponding `./build/...` command in the integrated terminal to run
the program. The Microsoft C/C++ extension recognizes the `$gcc` problem matcher.

### How the build fits together

1. `cmake --preset debug` reads [CMakePresets.json](CMakePresets.json),
   selects Ninja and generates build instructions in `build/debug/`.
   Release has its own directory and compiler settings.
2. `cmake --build --preset debug` asks Ninja to compile and link the targets
   defined in [CMakeLists.txt](CMakeLists.txt). The shell's `&&` runs this
   step only if configuration succeeded.
3. The static library `nexus_core` implements [`nexus::version()`](src/version.cpp).
   CMake supplies the version from `project(... VERSION ...)` when compiling
   the library. [The executable](apps/main.cpp) includes the
   [public declaration](include/nexus/version.hpp) and links against the library.

### Rebuild or fix a missing compiler

To start Debug from scratch, remove only the generated `build/debug/`
directory and repeat the Debug commands above. Release stays intact.

If CMake reports a missing `CMAKE_CXX_COMPILER`, check `c++ --version` and
install a compiler with C++23 support if needed. CMake caches the compiler
path. With a fresh Debug directory, you can select an installed compiler
explicitly, for example with `CXX=g++ cmake --preset debug`, then run
`cmake --build --preset debug`. If Ninja is missing, install it and check
`ninja --version` in the same terminal that runs the build.

## Where files belong

| Directory | Contents |
| --- | --- |
| `include/nexus/` | Public C++ headers that callers include as `<nexus/...>`. |
| `src/` | Library implementations and private headers. Mirror the public module names here. |
| `apps/` | Executable entry points, such as the runtime and client programs. |
| `tests/` | Unit, integration and stress tests, along with their fixtures. |
| `benchmarks/` | Performance benchmarks and the workloads they measure. |
| `configs/` | Shared defaults and example configuration files without secrets. |
| `scripts/` | Developer tools and automation for building, checking and running the project. |
| `docs/` | Design notes, architecture decisions and benchmark reports. |

Git tracks files, so empty directories contain a `.gitkeep` placeholder.
Remove it when you add the first real file to that directory.

## Automated checks

Keep local build output in `build/` and runtime logs in `logs/`. Both checks
use Git to clone the current **committed** branch into a temporary directory.
They leave your working files and local build directories alone.

```sh
./scripts/check-checkout.sh
python3 tests/check_builds.py
```

The shell check verifies the layout and ignore rules. The build check uses
Python 3.7+ and its standard library to compare VS Code tasks with the commands
above, build both presets, check version output and exit status, rebuild
Debug after deleting its output, and verify the missing compiler diagnostic.
