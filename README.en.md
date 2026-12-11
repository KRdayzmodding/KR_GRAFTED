<div align="center">
    <a href="https://github.com/KRdayzmodding/KR_GRAFTED"><img src="docs/assets/banner.png" alt="KR GRAFTED" /></a>
</div>

<div align="center">
    <a href="https://github.com/KRdayzmodding/KR_GRAFTED/releases/latest"><img src="https://img.shields.io/github/v/release/KRdayzmodding/KR_GRAFTED?label=release&color=success&style=for-the-badge" alt="release" /></a>
    <a href="https://github.com/KRdayzmodding/KR_GRAFTED/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/KRdayzmodding/KR_GRAFTED/ci.yml?branch=main&label=CI&style=for-the-badge" alt="CI" /></a>
    <a href="#license"><img src="https://img.shields.io/badge/license-GPL--3.0--or--later%20%2B%20plugin%20exception-blue?style=for-the-badge" alt="license: GPL-3.0-or-later with plugin exception" /></a>
    <a href="CONTRIBUTING.md#1-окружение"><img src="https://img.shields.io/badge/C%2B%2B26-clang--cl%20%C2%B7%20Windows-orange?style=for-the-badge" alt="C++26 · clang-cl · Windows" /></a>
</div>

<div align="center">
    <a href="CONTRIBUTING.md"><b>Contributing</b></a>
    &bull; <a href="https://github.com/KRdayzmodding/KR_GRAFTED/discussions"><b>Discussions</b></a>
    &bull; <a href="https://github.com/KRdayzmodding/KR_GRAFTED/releases"><b>Builds</b></a>
    &bull; <a href="CHANGELOG.md"><b>Changelog</b></a>
    &bull; <a href="README.md"><b>По-русски</b></a>
</div>

<br />

<div align="center">
  📎DayZ C++ Mod-Loader/Framework
</div>

<div align="center">
  <sub>
    Built with love
    &bull; Brought to you by <a href="https://github.com/KRdayzmodding">@KR</a>
    and other <a href="https://github.com/KRdayzmodding/KR_GRAFTED/graphs/contributors">contributors</a>
  </sub>
</div>

# Introduction

**One C++ entry — both an engine native and a `proto native` for script. No hardcoded addresses.**

> The full documentation is in Russian: [README.md](README.md). This page is the short
> version for people who just found the project.

GRAFT grafts C++ onto DayZ's Enfusion engine. You don't call the engine from the outside
and you don't patch it by address: your code becomes part of it, and the engine calls you
directly. The graft point is found at runtime by the *names* of vanilla natives — so a
game patch moves addresses, it doesn't break the graft.

## A whole mod

A mod that keeps players with junk nicknames off the server. Enforce has no regular
expressions at all; C++ has them in the standard library. Three files — and the build
writes the middle one.

**C++ — `src/plugin.cpp`, the entire plugin:**

```cpp
#include <regex>
#include <string_view>

#include <graft/native.hpp>

GRAFT_PLUGIN("MYMOD", 1);                       // DLL passport: name and version

// A plain C++ function with plain types: string_view arrives without a copy.
bool IsValidNick(std::string_view nick) {
    static const std::regex ok{R"(^[A-Za-z][A-Za-z0-9_]{2,15}$)"};
    return std::regex_match(nick.begin(), nick.end(), ok);
}

GRAFT_BINDINGS("3_Game") {                      // registration: script name and module
    bind.global<&IsValidNick>("IsValidNick");
}
```

**Declaration — `mod/MYMOD/scripts/3_Game/grafted_natives_MYMOD.c`, printed by the build:**

```c
#ifdef GRAFTED_MYMOD
proto native bool IsValidNick(string p0);
#endif
```

**Script — `mod/MYMOD/scripts/5_Mission/mymod.c`, an ordinary DayZ mod:**

```c
modded class MissionServer
{
    override void InvokeOnConnect(PlayerBase player, PlayerIdentity identity)
    {
        super.InvokeOnConnect(player, identity);

        if (!IsValidNick(identity.GetPlainName()))
            GetGame().DisconnectPlayer(identity);
    }
}
```

From the script side `IsValidNick` is indistinguishable from a vanilla native. From the
C++ side it is an ordinary function the engine calls directly, by address. Need code on
every frame too? That's `GRAFT_ON_TICK(dt) { ... }` — see [examples/players](examples/players/).
Since 0.6 a plugin can live on events instead of the tick. `graft::on<E> started{&start};` declared at
file scope subscribes for the plugin's lifetime; `graft::post` runs work on the script
thread from any thread; `graft::every` / `graft::after` start timers that run until cancelled. The host publishes
base events (`running`, `tick`, `mission_ready`, `players_online`, `player_joined`, `player_left`) and polls the
engine for them only while someone listens; an event nobody listens to costs one counter read. See
`graft/events.hpp` and the Russian README.

That ships as:

```
<game>/hid.dll                                   host, one per installation
@MYMOD/addons/MYMOD.pbo                          your mod, as usual
@MYMOD/grafted/MYMOD.grafted.dll                 plugin — next to addons/
@MYMOD/scripts/3_Game/grafted_natives_MYMOD.c    declarations, printed by the build
```

Script declarations are a build artifact, like protobuf's `.pb.cc`: nobody writes them by
hand, so they cannot drift from the C++.

## Requirements

Windows, Visual Studio 2022 (for the Windows SDK and STL), clang-cl 17+, CMake 3.30+,
Ninja. Build from the **x64 Native Tools Command Prompt for VS** — clang-cl takes the SDK
paths from that shell's environment.

```bat
cmake --preset release
cmake --build --preset release
```

## Your own plugin

The whole mod project is a single CMakeLists:

```cmake
file(DOWNLOAD https://raw.githubusercontent.com/KRdayzmodding/KR_GRAFTED/main/cmake/graft.boot.cmake
     "${CMAKE_BINARY_DIR}/graft.boot.cmake")
include("${CMAKE_BINARY_DIR}/graft.boot.cmake")
graft_import(graft https://github.com/KRdayzmodding/KR_GRAFTED TAG v0.6.0)

graft_plugin(mymod NAME MYMOD VERSION 1 SOURCES src/plugin.cpp MODULES 3_Game)
```

Pin a tag, never `main` — that's where graft itself is developed. The host verifies
`GRAFT_ABI_VERSION` and `GRAFT_LAYOUT_VERSION` at load time and rejects a plugin built
against different ones, so ABI bumps are announced in [CHANGELOG.md](CHANGELOG.md).

Start from [examples/hello](examples/hello/).

The script name of a binding is the C++ function's own name. Bindings can carry argument
names and a description (`bind.global<&F>({.args = "slot, zone", .doc = "What it
does."})` — both land in the generated declarations), take `graft::value` for "any type"
next to ordinary types, and return values through `f32&` / `int&` out arguments. A
brand-new script class derives from `graft::new_class<"Name">`; its base is a C++ type,
`graft::new_class<"Child", Base>`, with real inheritance: the child adds its own fields and
one script object has one C++ instance. See [examples/minimal](examples/minimal/).

Beyond natives, a plugin can reach engine code itself — still without a single hardcoded
address. Find a function by a string it uses (`scan::function_referencing`), by RTTI
(`scan::rtti_vtable`) or by a signature (`graft/scan.hpp`); verify it against the listing
from your debugger, written as assembly lines (`scan::code` from `graft/asm.hpp`, which is
included separately), and read field offsets out of the signature's holes; hook it one by
one or as a batch (`graft::hook`, `graft::hook_all`, a guarded detour via
`graft::hook<&detour>`); call real C++ engine methods (`scan::member_call`) and read world
positions (`graft::position`). Every search answers with `std::expected<T, graft::miss>`: a
miss names its reason (`not_found`, `ambiguous`, `unreadable`) instead of coming back as a
zero address. A complete example is in the Russian README, section
[«Привязка к ассемблерному коду»](README.md#привязка-к-ассемблерному-коду); the reference
is [docs/engine-access.md](docs/engine-access.md).

The hooking contract is "before the engine starts". Hooks go in from
`graft::on<graft::loaded> hooked{&install_hooks};` declared at file scope: the plugin entry runs it once
the host has introduced itself, while the exe's main thread waits at its entry point until the host
has loaded every plugin (since 0.6.1) — the engine has not run a single line yet. `GRAFT_ON_LOAD()` is
deprecated since 0.6.1 (a build warning) and still works the same way.

## Client

The host loads into the client the same way as on a server: plugins come from `-mod=`,
`-serverMod=` and `<game>/grafted`, including mods under `!Workshop`, and the log is written
at once to the game profile, next to the script and crash logs: `-profiles=` (a relative
path counts from the game folder, as the engine does), or `%LOCALAPPDATA%\DayZ` when there is
none (`DayZ Exp` for Experimental) — the same rule as on a server. A plugin runs
with the player's rights, so which mods carry one is the player's call.

- Role comes from the exe name: `DayZServer_x64.exe` and `DayZDiag_x64.exe -server` are
  servers, anything else is a client. The role only decides whether the host watches
  for BattlEye.
- **BattlEye:** the host does not work under it. Through `DayZ_BE.exe` BattlEye blocks
  `hid.dll` and the game does not start (measured on 1.29,
  [RESEARCH/theory/client.md](RESEARCH/theory/client.md)); run `DayZ_x64.exe` directly or
  `DayZ_BE.exe -noBE`, against a server without BattlEye. If BattlEye does end up in the
  process after the host (the engine loads `BEClient_x64.dll` lazily, on joining a
  server), the host **terminates the game** (exit code `0xBE`) and logs why. Hooks cannot
  be rolled back safely and plugins are never unloaded, so there is no "carry on without".
- **Known issue:** a client running a mod that declares a plugin native crashes inside the
  engine when the game exits (minidump; the game has finished its work by then). Cause not
  established, details in [RESEARCH/theory/client.md](RESEARCH/theory/client.md).

## License

**GPL-3.0-or-later** ([LICENSE](LICENSE)) plus the **GRAFT plugin exception 1.0**
([LICENSE-EXCEPTION](LICENSE-EXCEPTION)), an additional permission under GPL §7 —
mechanically the same as OpenJDK's Classpath Exception or GCC's Runtime Library Exception.

The line it draws:

| what you do | what you owe |
|---|---|
| write a mod on GRAFT — closed, paid, anything | **nothing** |
| inline `graft/*.hpp` into your plugin, load through the host ABI | nothing |
| ship the generated `grafted_natives_MYMOD.c` inside your PBO | nothing |
| modify platform files and distribute the result | GPLv3 on all of it, fork included |
| write your own host instead | GPLv3 — that's not a plugin, the exception doesn't apply |

Making money on what you build **on top of** GRAFT is unrestricted; closing the platform
itself is not. Note that the name is not licensed (GPLv3 §7e), and Bohemia's own rules on
DayZ mod monetization apply on top of all this — GRAFT's license neither grants nor
overrides them.

Third-party code (safetyhook under BSL-1.0; Zydis and Zycore, both MIT; all linked into
`hid.dll`): [THIRD_PARTY.md](THIRD_PARTY.md).

## Contributing

[CONTRIBUTING.md](CONTRIBUTING.md) — environment, build, the test-first rule, what will
not be merged. [docs/CLA.md](docs/CLA.md) — one-time contributor agreement, signed by a
bot on your first PR. [SECURITY.md](SECURITY.md) — the host runs inside the game and
server process, so vulnerabilities go to a private channel, never to the issue tracker.

Questions about *using* GRAFT belong in
[Discussions](https://github.com/KRdayzmodding/KR_GRAFTED/discussions), not in issues.
