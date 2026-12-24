# Grail Runs mod

An unofficial, fan-made mod for [Grail](https://store.steampowered.com/app/3597200/Grail/) by Sokpop Collective. Not made or supported by Sokpop.

- **Save run** on the run-end screen: keeps the whole deck (levels, enchantments, stickers, permanent boosts), traits, stats and a screenshot.
- **Saved runs** on the main menu: browse every saved run with the numbers the game itself would show. Runs that beat the Dark Desire get a golden grail badge. Give any run your own name, and use the drop-down to list only one hero's runs.
- **Deck battles**: pick any two saved decks and watch them fight on the game's real battle screen, with the game's own rules. Battles are fully offline. While one runs, the mod blocks saves, achievements, coins, rewards and every server message, then puts the game back exactly as it was.

Made for Grail v1.5.0 (Windows, Steam). Players: download the release zip, run `INSTALL.bat`, start Grail. See `GrailRunsMod/README.txt` in the release for details.

## No game files included
The mod ships none of Grail's art or fonts. On first start it builds the pictures it needs from the player's own `data.win` (`src/assets.cpp`), and rebuilds them after a game update.

## How it works
`version.dll` is a proxy for the Windows DLL of the same name (`src/proxy.cpp`). Grail is a GameMaker (YYC) game. At start-up the mod:
- maps the compiled GML functions (`src/gm.cpp`);
- hooks a few of them with SafetyHook (`src/hooks.cpp`, `src/battle.cpp`);
- calls the game's own scripts to rebuild cards and run battles;
- draws its screens with Dear ImGui over the game's Direct3D 11 output (`src/overlay.cpp`, `src/ui.cpp`).

## Building
MinGW-w64 GCC 13+ (C++23). Everything else is in `third_party/`.

```
./build.sh                       # Linux: needs g++-mingw-w64-x86-64-posix
CXX=g++ CC=gcc ./build.sh        # Windows: MSYS2 UCRT64 shell with mingw-w64-ucrt-x86_64-gcc
```

The result is `version.dll`. Copy it next to `grail.exe`.

## License
MIT for the mod's code (`LICENSE.txt`). Third-party code under its own licenses (`THIRD_PARTY_LICENSES.txt`):
- Dear ImGui
- SafetyHook (a modified copy, see `src/safetyhook_patched.cpp`)
- Zydis
- nlohmann/json
- stb
- bzip2

Grail and all its content belong to Sokpop Collective.
