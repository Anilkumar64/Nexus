# NEXUS Core

NEXUS Core is the C++23 and Linux foundation for the NEXUS networking engine.
This initial checkout defines the project layout. There is no build target yet.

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

## Check a clean checkout

Keep local build output in `build/` and runtime logs in `logs/`. From the
repository root, run the following check with Git and a POSIX shell.

```sh
./scripts/check-checkout.sh
```

The script clones the current **committed** branch into a temporary directory,
checks the layout, creates sample build output, logs and editor caches, and
fails if Git reports any changes. It removes the temporary clone on exit.
