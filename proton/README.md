# Aurora Proton

This directory keeps only the runtime entry point [`aurora-proton`](aurora-proton),
which launches an ARM64 Proton compatibility tool under `userpages 4k`
(see [`docs/native-proton-wrapper.md`](../docs/native-proton-wrapper.md)).

## Where Proton, Wine, DXVK, vkd3d-proton and FEX patches live

The carried `.patch` queue that previously lived in this directory has been
retired. All Proton and component changes now live in their own Aurora Silicon
git repositories:

- **Proton (superproject):** https://github.com/aurora-silicon/Proton (wired in `main` @ `bcef35274d`)
- **Wine:** https://github.com/aurora-silicon/wine
- **vkd3d-proton:** https://github.com/aurora-silicon/vkd3d-proton
- **DXVK:** https://github.com/aurora-silicon/dxvk
- **FEX:** https://github.com/aurora-silicon/fex

Do not add new `.patch` files under `proton/` here. Open pull requests directly
against the target repository above.

Historical patch-based `aurora-proton` distribution builds (including the
2 January 2027 update pinned to `4d4e948f` / `44e93652` / `2d597774`) remain
reproducible from their pinned commits in git history.
