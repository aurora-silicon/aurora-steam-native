# CPU limit for Cyberpunk 2077

`libexec/aurora-cpu-topology` picks a small group of performance cores and names them in `WINE_CPU_TOPOLOGY`. Wine then reports only those CPUs to the game and starts its threads on them. Cyberpunk 2077 (`1091500`) is the only game it changes.

The M5 Max laptop (12 Performance and 6 Super cores) and M5 Ultra desktop (24 Performance and 12 Super cores across two dies) have been measured. The choice on other computers follows from the rules below.

## Control

- `AURORA_CPU_TOPOLOGY=0 %command%` in the game's Launch Options turns it off.
- `WINE_CPU_TOPOLOGY` or `PROTON_CPU_TOPOLOGY` set by you, in Launch Options or Proton's `user_settings.py`, is kept. So is a CPU affinity the game was started with, which Proton turns into `WINE_CPU_TOPOLOGY` itself.
- Run `libexec/aurora-cpu-topology` to print the value for this computer.

## How it reaches the game

Steam starts the compatibility tool's `proton` directly, so nothing in the launcher runs once per game. GE-Proton and Aurora Proton do load a fix from `~/.config/protonfixes/localfixes/<app ID>.py` just before the game. `steam-native4k-launch-loop.sh` puts a copy of `aurora-cpu-topology` there as `1091500.py` when Steam starts, and replaces it when the launcher is updated. Games started from Steam and from Aurora Play both take this path.

- A `1091500.py` of your own is left alone. To edit ours, remove its `Managed by` line.
- A local fix hides the one Proton brings for the same game. Ours runs that one too.
- Valve's own Proton does not have protonfixes, so it shows every CPU.
- Packages must install `libexec/aurora-cpu-topology` next to the launch loop. Without it the console log has a warning and nothing changes.

## Which CPUs

CPU topology comes from `/sys/devices/system/cpu`, and desktop vs. laptop power is detected from `/sys/class/power_supply` (presence of a non-`Device`-scoped `Battery` entry; missing or unreadable sysfs defaults conservatively to laptop):

1. With eight CPUs online or fewer, there is no limit.
2. CPUs that share a cpufreq policy form a cluster. Every online CPU needs a policy and a `cpuinfo_max_freq`; otherwise there is no limit. Linux scales `cpu_capacity` by clock speed only with cpufreq, so the capacity alone can make efficiency cores look like performance cores.
3. A performance core has at least 80% of the highest `cpuinfo_max_freq` and, when every online CPU has a `cpu_capacity`, also at least 65% of the largest one. All others are efficiency cores and are never used. Both are checked because an efficiency core can reach 70% of a performance core's clock, and because Linux reports 1024 for every CPU when the device tree lacks some capacities. Wine rejects CPU numbers equal to or above the number of online CPUs, so with a CPU offline the highest numbers are skipped too.
4. On battery-equipped laptops, the remaining cores are tried from the lowest capacity up (and lowest clock up where capacities are equal or missing) to preserve GPU power headroom. On AC-only desktops with no system battery, they are tried from the highest capacity down (and highest clock down) so the game runs on the fastest cores. In either order, the first kind with at least six cores is used, taking up to eight cores from as few clusters as possible. One cluster of six is enough, so a second cluster is not woken for two more cores. The exception is a laptop with two kinds of performance cores and at least ten of the slower kind: it uses ten of those, because six hold back the frame rate at low settings, and the faster cores stay free.
5. If no single kind has six cores, all performance cores are considered together. With fewer than six in total, there is no limit.

| Clusters | Power | Result |
|---|---|---|
| 6 + 6 at 754, 6 at 1024 | laptop (system battery) | `10:0,1,2,3,4,5,6,7,8,9` |
| 6 + 6 at 754, 6 at 1024 (×2 dies) | desktop (AC only) | `6:12,13,14,15,16,17` |
| 4 + 4 at 754, 6 at 1024 | laptop (system battery) | the eight cores at 754 |
| 4 + 4 at 754, 6 at 1024 | desktop (AC only) | the six cores at 1024 |
| 4 + 4 + 4 performance, 4 efficiency | either | eight performance cores |
| 4 performance, 6 efficiency | either | no limit |
| 4 performance, 4 efficiency | either | no limit |
| any, without cpufreq | either | no limit |

## Other programs that place threads

`WINE_CPU_TOPOLOGY` sets how many CPUs the game counts and where Wine starts each thread. A program that changes the affinity later still wins:

- [`aurora-core-pin`](heterogeneous-core-pinner.md) finds its cores in sysfs and works as before. It moves the threads it knows to the Super cores and `wine_threadpool` to all Performance cores. The others stay on the limited set.
- GameMode with `pin_cores=yes` moves every thread of a registered game to its own choice of cores, again every few seconds. The game still counts only the CPUs in the set but runs on GameMode's cores. `alarm-aurora` (`aurora-gamemode`) and `nixos-aurora` (`modules/gamemode.nix`) both set `pin_cores=yes` by default. The `steam` package of `alarm-aurora` also registers every game; `AURORA_STEAM_GAMEMODE=0` turns that off.
- Aurora Wine ([`aurora-silicon/wine`](https://github.com/aurora-silicon/wine)) moves the queue and fence threads of vkd3d-proton and DXVK to equivalent cores left out of the set, such as 10 and 11 on the M5 Max laptop.

A thread on a CPU outside the set gets that CPU's host number from `GetCurrentProcessorNumber`.
