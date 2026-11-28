# 0005. Constructors run before the program and destructors after, dependencies first

Status: accepted

## Context

Most real programs and libraries rely on code that runs *around* `main`: constructors that set a library up before
anyone calls it, and destructors that tidy up (flush buffers, release resources) when the program ends. ELF
describes them in the dynamic section. A library must be ready before the modules that use it, so the order
matters, and it must be the same on every run.

## Decision

- The loader reads the functions of a module: for initialization, the `DT_PREINIT_ARRAY` (the program only), then
  `DT_INIT`, then the `DT_INIT_ARRAY` entries; for finalization, the `DT_FINI_ARRAY` entries from the last to the
  first, then `DT_FINI`. Entries equal to 0 or -1 are skipped. It does this after relocation, because the arrays
  hold relocated pointers.
- `core` orders the modules with a depth-first walk of `DT_NEEDED`, post-order, starting from the program: every
  module comes after the libraries it needs, and a library needed by several modules comes once, first. The
  finalization order is the exact reverse.
- `runElf` runs the constructors (with `argc`, `argv`, `envp` all zero), then the entry point, then the destructors.
  - If the program calls `exit` from a constructor, the remaining constructors and the entry point are skipped, and
    the destructors still run.
  - Destructors run after a normal return and after `exit`. An `exit` requested by a destructor changes nothing.
  - A call to an unimplemented function, anywhere in this sequence, ends the run with the usual report.

## Consequences

- A library that depends on its constructors works, and its destructors run after the program's.
- The order is the same as the dynamic linker's for acyclic dependencies. For a cycle, the walk cuts it where it
  first meets it.
- A crash of guest code kills the process, and no destructor runs: as for any program killed by a signal.
- The functions receive empty `argv` and `envp`. Real arguments and the environment come with the program's
  startup, later.
- Threads, thread-local storage and `atexit` handlers registered at run time are not covered yet.
