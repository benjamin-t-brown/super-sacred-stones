# VitaSDK section-relative aliasing probe

Standalone PlayStation Vita probe for the design in
[`docs/DESIGN-VITA-PORT.md`](../../../docs/DESIGN-VITA-PORT.md). It does not
modify or link any part of the game build.

`src/regions.S` defines two aligned, loadable backing sections that stand in for
the GBA regions:

| Section        | Backing | Alias offset | Symbol                 |
| -------------- | ------- | ------------ | ---------------------- |
| `.fe8_ewram`   | 256 KiB | `0x1000`     | `probe_ewram_alias`    |
| `.fe8_iwram`   | 32 KiB  | `0x100`      | `probe_iwram_alias`    |

`src/pointer_init.c` is a separate translation unit containing both initialized
pointer globals and code references to the aliases. At runtime `src/main.c`
checks:

1. both aliases resolve at the expected nonzero offsets inside their sections
   and stay within the backing ranges;
2. executable-code references (direct and via a function call) and initialized
   pointer data agree with the alias addresses;
3. writes through one alias are readable through the section base plus offset,
   through the initialized pointer and through the code reference (and vice
   versa) for both regions;
4. the two backing ranges are distinct.

The result is written to `ux0:data/fe8_vita_probe_result.txt`, printed to the
Vita debug log, and shown full-screen as a large green `PASS` or red `FAIL`.
The display stays up until START is pressed or about 30 seconds pass. The VPK
uses the distinct Title ID `FE8SPRB01`.

## Cross-build on Windows

```sh
cmake -S packaging/vita/probe -B build-vita-eu/probe -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=C:/progs/vitasdk/share/vita.toolchain.cmake
cmake --build build-vita-eu/probe
python -c "import zipfile; z=zipfile.ZipFile('build-vita-eu/probe/fe8_vita_probe.vpk'); assert {'eboot.bin', 'sce_sys/param.sfo'} <= set(z.namelist()); assert z.testzip() is None"
```

The VPK contains `eboot.bin` (the converted SELF) and `sce_sys/param.sfo`.
Build directories are ignored by the repository `.gitignore`.

## Static verification vs target execution

Static verification on the development host inspects the intermediate ARM ELF
(`build-vita-eu/probe/fe8_vita_probe`), its relocations, and the VPK:

```sh
C:/progs/vitasdk/bin/arm-vita-eabi-readelf.exe -sW build-vita-eu/probe/fe8_vita_probe
C:/progs/vitasdk/bin/arm-vita-eabi-readelf.exe -rW build-vita-eu/probe/fe8_vita_probe
C:/progs/vitasdk/bin/arm-vita-eabi-readelf.exe -SW build-vita-eu/probe/fe8_vita_probe
C:/progs/vitasdk/bin/arm-vita-eabi-objdump.exe -d build-vita-eu/probe/fe8_vita_probe
```

Expected static evidence:

- `probe_ewram_storage` and `probe_ewram_alias` are in `.fe8_ewram` with a
  value difference of `0x1000`; `probe_iwram_storage` and
  `probe_iwram_alias` are in `.fe8_iwram` with a difference of `0x100`.
- `.fe8_ewram` and `.fe8_iwram` are distinct aligned sections.
- Relocations reference the aliases for the initialized pointers and code
  references, and survive into the converted SELF.
- `fe8_vita_probe.vpk` is a valid ZIP with `eboot.bin` and `sce_sys/param.sfo`,
  and `eboot.bin` is a SELF/SCE executable rather than the raw ARM ELF.

Static verification does not execute target code. Target execution remains
pending until the probe is run in Vita3K or on physical hardware; that run
produces the on-screen PASS/FAIL and `ux0:data/fe8_vita_probe_result.txt`.
