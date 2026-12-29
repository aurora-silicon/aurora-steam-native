# Agent and contributor rules: aurora-steam-native

**Rulebook:** follow the Aurora Silicon rulebook, https://github.com/aurora-silicon/agent-guidelines/blob/main/AGENTS.md. It applies to every agent and contributor, whoever runs them. This file adds the repo specifics.

## Repo notes

- Default branch: `main`. Open pull requests against it from `feat/`, `fix/` or `wip/` branches.
- Reviews and merges: Core (https://github.com/aurora-silicon/agent-guidelines/blob/main/policy/access-tiers.md).
- Proton component patches: Wine, DXVK, vkd3d-proton, FEX and Proton patches do not belong in `proton/` here. Open pull requests directly in `aurora-silicon/{Proton,wine,vkd3d-proton,dxvk,fex}` instead; `proton/` in this repository keeps only the `aurora-proton` runtime wrapper.
