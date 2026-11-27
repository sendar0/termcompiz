# Termcompiz

Four live shells occupy the four sides of a desktop cube. Grab it, turn it, and zoom into another shell. Commands keep running on the hidden faces. The perspective, lighting, and floor grid are drawn with colored terminal cells.

Without the Compiz cube, things just aren’t the same. Sure, you can switch tabs to check your tests, but rotating your terminal 90° buys you another half-second to believe they passed. A must-have for every self-respecting programmer.

![Four live shells on a rotating terminal cube: start the tests, turn to Vim, then return to see the tests pass.](./termcompiz-demo.gif)

[Watch the full-resolution demo](./termcompiz-demo.mp4)

## Run

Build in this directory with a C11 compiler, Make, pkg-config, and the libvterm development headers. Run in a UTF-8, true-color terminal on Linux.

```sh
make
./termcompiz
```

The cube opens with face 1 selected. Press **Enter** to work in its shell. Press **Ctrl+G** to grab the cube again.

| In the cube | Action |
| --- | --- |
| ← / → or H / L | Turn one face, wrapping around all four |
| ↑ / ↓ | Tilt up or down |
| Left-button drag | Rotate and tilt freely |
| Mouse wheel | Turn one face |
| 1–4 or click a face number in the footer | Select a face |
| Enter or click a cube face | Open that shell |
| Esc | Return to the shell you grabbed |
| Q | Quit Termcompiz and close its sessions |

While typing in a shell, **Ctrl+Alt+←/→** turns directly to the neighboring shell. If your desktop captures that shortcut, use **Ctrl+G**, an arrow, then **Enter**.

Each face starts an interactive copy of `$SHELL` in the launch directory, with its own pseudo-terminal, working directory, and shell variables. `$TERMCOMPIZ_FACE` contains its number. Exiting a shell leaves its face available for restart with **Enter**.

## Verify

`make test` uses Python 3 to drive the application through a pseudo-terminal, switch between live sessions, and check the resulting screen and terminal settings.
