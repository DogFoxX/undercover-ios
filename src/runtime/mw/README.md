MW Physics: Need for Speed Most Wanted's car physics
====================================================

`decomp/` and `cars.inc` come from **UndercoverMWPhysics** by gaycoderprincess
(https://github.com/gaycoderprincess/UndercoverMWPhysics, https://nfsmods.xyz/mod/7339), a plugin for the PC game, and
are under the Mozilla Public License 2.0 (`LICENSE`). They were changed for this port: what the plugin does with the PC
game's memory is done through `game.h`, its wheels are the game's own, and its menus and logs are gone. The physics are
as they were. The plugin in turn is built on Brawltendo's and dbalatoni13's work on Most Wanted's code.

- `game.h`: the 360 game's objects, as the plugin's code expects them.
- `mw_physics.cpp`: puts the physics into the game: which cars, and the hooks. Addresses: `recomp/NOTES.md`, "MW Physics".
- `cars.inc`: each car's values, made by `gen_cars.py` from the plugin's `CarDataDump`.
