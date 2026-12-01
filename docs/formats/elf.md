# ELF support

What the loader (`src/loader/elf`) accepts today. Anything not listed is refused with a message, or ignored
where noted.

## File

| Feature | Support |
|---|---|
| Class, byte order, machine | ELF64, little-endian, x86-64 only |
| `ET_EXEC` (fixed addresses) | Yes: segments go where they were linked |
| `ET_DYN` (position-independent) | Yes: loaded at a base address chosen by the host (default `0x400000`) |
| Other types (`ET_REL`, `ET_CORE`...) | Refused |
| Program headers | 1 to 256, each 56 bytes |

## Segments

| Segment | Support |
|---|---|
| `PT_LOAD` | Mapped with the permissions of its flags. The bytes beyond the file data are zero (`.bss`) |
| `PT_DYNAMIC` | Parsed for `ET_DYN` |
| `PT_NOTE`, `PT_GNU_STACK`, `PT_GNU_RELRO`... | Ignored. In particular, `RELRO` is not applied: relocated data stays writable |
| `PT_TLS` | The program's own is supported (see below). A library with one is refused |

### Thread-local storage

The `PT_TLS` segment of the program is the template of its thread-local storage: `.tdata` (the file part) is copied
into the thread's block and `.tbss` (the rest, up to the memory size) is zeroed. The template is checked when the
file is parsed: at most one segment, file size not above memory size, alignment a power of two up to 16 KiB, size up
to 16 MiB, and the initialized part inside a loadable segment. Code that addresses its variables as `%fs:offset`
(the local-exec model, which linkers use for executables) works. See
[ADR 0006](../adr/0006-thread-local-storage-and-the-fs-register.md) for the layout and the FS switching, and for what
is not supported yet (libraries, `TPOFF64`, `DTPMOD64`, `__tls_get_addr`, several threads).

A segment does not need to start on a page boundary, but two segments cannot share a 16 KiB guest page.
Linking with `-z max-page-size=0x4000` keeps them apart. The entry point must be inside an executable segment,
and every address must be below 2^47.

## Dynamic section

| Tag | Support |
|---|---|
| `DT_NEEDED` | The library is provided by the host (see [HLE](../hle/README.md)) or is a file found in the library directories (see [Shared libraries](#shared-libraries)); else the program is refused |
| `DT_SYMTAB`, `DT_STRTAB`, `DT_STRSZ`, `DT_SYMENT` | Read (`DT_SYMENT` must be 24) |
| `DT_RELA`, `DT_RELASZ`, `DT_RELAENT` | Read (`DT_RELAENT` must be 24) |
| `DT_JMPREL`, `DT_PLTRELSZ` | Read: the PLT relocations, bound at load time |
| `DT_RELR`, `DT_RELRSZ` | Detected, refused (compact relocations are not supported) |
| `DT_GNU_HASH`, `DT_HASH` | Read to count the symbols a library exports |
| `DT_INIT`, `DT_INIT_ARRAY`, `DT_INIT_ARRAYSZ` | Read: the constructors, see [Initialization](#initialization-and-finalization) |
| `DT_FINI`, `DT_FINI_ARRAY`, `DT_FINI_ARRAYSZ` | Read: the destructors |
| `DT_PREINIT_ARRAY`, `DT_PREINIT_ARRAYSZ` | Read, used for the program itself only |
| Others | Ignored |

## Relocations

| Type | Meaning | Support |
|---|---|---|
| `R_X86_64_NONE` | nothing | Skipped |
| `R_X86_64_RELATIVE` | `base + addend` | Yes |
| `R_X86_64_64` | `symbol + addend` | Yes |
| `R_X86_64_GLOB_DAT` | `symbol` (GOT entry) | Yes |
| `R_X86_64_JUMP_SLOT` | `symbol` (PLT entry) | Yes, bound eagerly |
| Any other | | Refused with the type number |

A symbol defined by the program itself resolves to its own address. An imported symbol is resolved by name
through the host ([ADR 0003](../adr/0003-imports-bound-through-stubs.md)). An unresolved *weak* import
becomes 0.

## Shared libraries

A library a program needs is loaded from its file unless the host provides it. It must be `ET_DYN`. ZenithPS5 maps
it after the modules already loaded, and loads the libraries it needs in turn, once each.

Every module can use the symbols the others **export**: defined, global or weak, with default or protected
visibility (not hidden), functions and data (not sections, files or thread-local variables). The number of
symbols comes from the hash table: `DT_GNU_HASH` (walking the chains to the last symbol) or `DT_HASH`. A library
that has symbols but neither table is refused.

A symbol is looked up in the modules in load order (the program first), then in the host libraries, and
otherwise becomes an unimplemented stub ([ADR 0003](../adr/0003-imports-bound-through-stubs.md),
[ADR 0004](../adr/0004-programs-and-libraries-loaded-together.md)). Only the program's entry point has to be in an
executable segment: linkers leave the entry point of a library meaningless.

## Initialization and finalization

For `ET_DYN` modules, the functions named by the dynamic section run around the program
([ADR 0005](../adr/0005-constructors-and-destructors.md)):

1. before the entry point: the constructors of every module, **dependencies first** (a depth-first walk of
   `DT_NEEDED`). Within a module: `DT_PREINIT_ARRAY` (the program only), then `DT_INIT`, then `DT_INIT_ARRAY` in order;
2. the entry point;
3. after the program returns or calls `exit`: the destructors, in the reverse module order. Within a module:
   `DT_FINI_ARRAY` from the last entry to the first, then `DT_FINI`.

Array entries equal to 0 or -1 are skipped, as the system's dynamic linker does. Each function is called with
`argc`, `argv` and `envp` all zero. Fixed-address (`ET_EXEC`) programs have no dynamic section: their own startup
code is expected to do this.

## Not covered here

PS5 executables use their own container and dynamic tags. They are not handled by this loader, and no
decryption or signature handling is, or will be, part of this project (see the
[legal policy](../legal/policy.md)).
