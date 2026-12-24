# Wine: share the memory of DLL sections that can't be mapped

`wine-share-unaligned-image-sections.patch` changes `server/mapping.c`,
`dlls/ntdll/unix/virtual.c`, `include/Makefile.in` and adds
`include/wine/pe_image.h`.

## Problem

The kernel maps a file only at a page aligned offset. Linkers align the sections
of a PE file to 0x200 by default, so Wine often can't map them.
`map_file_into_view()` then falls back to `read()`, and each process gets a
private copy of the whole section. Windows shares these pages.

It adds up for Chromium based launchers. The Rockstar Games Social Club runs 6
to 8 processes that all load `libcef.dll`, and each one reads about 230 MB of it.

## Fix

For images with shared writable sections, wineserver already keeps a temp file
that all processes map. The patch puts large read-only sections with an unaligned
offset behind them in that file, and ntdll maps them from there with
`MAP_PRIVATE`. Pages that a process changes, for relocations or hooks, are copied
for that process only.

- Only DLLs, only sections of 1 MB or more, and only without write access.
- Only with 4K pages, as Proton runs on Aurora. With larger ones the usual 4K
  section alignment can't be mapped either, so wineserver doesn't make copies.
- The copy lives as long as the server's other shared mappings: until the last
  mapping of the DLL is gone.

wineserver and `ntdll.so` have to agree on the layout, so
`include/wine/pe_image.h` has the rule for both. The new sections come after the
existing ones, and ntdll checks that the file is large enough. An old server with
a new `ntdll.so`, or the other way round, falls back to `read()`. The same
happens if the server has no space for a copy.

## Costs

- A DLL that only one process loads takes the same memory as before, except for
  the pages that process changes. Those exist twice.
- The first process to load such a DLL waits for the server to copy it, and the
  server handles no other request in that time.
- Every process of the prefix can write to the file through its mapping handle,
  as with the shared sections. They run as the same user and can already write to
  each other's memory.

## Where it applies

With zero fuzz to ValveSoftware/wine `proton_11.0` and to the Wine tree of Aurora
Proton 11.9, with small offsets to `bleeding-edge`. It doesn't need the other
patches here.

## Using it

Apply it to the prepared Wine tree and run `autoreconf -f` and
`make dlls/ntdll/ntdll.so server/wineserver`. In a copy of the compatibility tool,
replace `files/lib/wine/aarch64-unix/ntdll.so` and
`files/bin-arm64/wineserver`. A package that replaces only `ntdll.so` gets no
sharing.
