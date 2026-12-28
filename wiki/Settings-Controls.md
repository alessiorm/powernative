# Settings: Controls

How you play: the on-screen controls, a controller, rumble, button mapping and motion aim. The defaults for every game are on **Settings > Controls** (Screen rotation is on **Settings > Picture**); per-game values are on the game page's **Controls** tab or in the in-game panel's **Controls** tab ([The in-game panel](Side-Panel-In-Game)).

<!-- TODO screenshot: Settings page, Controls card (On-screen controls, Rumble, Button mapping) -->

## On-screen controls

- **What it does:** the touch buttons over the game. **Auto** (default) draws nothing while a gamepad is connected, **On** always draws them, **Off** never. For every game.
- **When to toggle:** Off if the controls get in the way and you play with a controller.
- **Show / hide button** (a switch): the small button at the top centre that hides the on-screen controls. Default on. A long press on it opens the in-game panel.
- In the in-game panel (Controls tab): **Opacity**, **Size** (60 to 150 %), **Vibrate on press**, **Show the log over the game**, **Show / hide button (top centre)**, **Reset the controls**, **Edit the controls layout…** (drag a group to move it; a second finger resizes it, 50 to 200 %; tap a single button, stick or D-pad to hide it, for example the L3 / R3 clicks or the shoulder buttons, and tap it again to bring it back, a hidden one shows faint with a stroke through it in the editor and is not drawn in play; the last visible control cannot be hidden, and **Reset the controls** shows them all; the layout and the hidden controls are kept per screen shape, so a foldable keeps one layout per screen) and **Position (this screen)** for the picture: Top, Centre, Bottom.

## Touch input

- **What it does:** only for a game that reads a mouse (Mewgenics). On the game page (Controls tab) and in the in-game panel (Controls tab): **Virtual gamepad** (default) keeps the on-screen controls as set above; **Mouse** hides them and turns the touch screen into the game's mouse; **Off** hides them and leaves touches to the game's touch screen. A change applies at once while the game runs. A controller works in all three.
- **Mouse:** touch and slide to point (hover, no click), a quick tap is a left click, tap then touch again near it within the drag and drop window and hold or move to drag (that first tap does not click), two quick taps are a double click, a quick two-finger tap is a right click. A single tap's click comes one window after the finger lifts: the time a second touch has to make it a drag or a double click.
- **Mouse settings** (shown only while Touch input is Mouse; in the in-game panel they take the place of the on-screen controls' rows):
  - **Mouse position:** **Snap to touch** (default) moves the pointer to the finger; **Keep last position** leaves it where it is and moves it by the finger's movement, like a trackpad, and taps click where the pointer is.
  - **Drag and drop action:** **Double tap then drag** (default, as above) or **Tap and hold**: keep the finger still for the window to press the button, then move to drag; lifting sooner is a click at once.
  - **Drag and drop window:** 100 to 500 ms (default 150 ms): the time for the second tap, or the hold, and the delay of a single click with Double tap then drag.
- **Switching back:** Mouse and Off draw no panel handle; open the in-game panel with Back or the controller's buttons (Open the in-game panel, below).

## Screen rotation
- **What it does:** **Landscape** (default) or **Automatic**, for the game screen.

## Open the in-game panel
- **What it does:** how a controller opens the in-game panel: **Home, or hold - and + (half a second)** (default), **Home button only**, **Hold - and + only (half a second)**, or **Off**. In the panel the D-pad or left stick moves the focus, A presses, B closes, L and R switch tabs.
- **What to expect:** while the panel is open no controller input reaches the game, and every button the game holds is released when it opens.

## Per game
**Rumble**, **On-screen controls**, **Screen rotation** and **Open the in-game panel** are also on each game's page (Controls tab; the ones you never changed are behind **More**). A row gets a **Changed** tag when you pick a value for that game; **Default (Settings: <value>)** at the top of its list clears the game's own value again.

## Players and controllers
Each connected gamepad is a player of its own. The in-game panel's **Controllers > Player 1** (shown while a gamepad is connected) picks which one is player 1, or **Automatic**; the choice is kept for every game.

## Rumble
- **What it does:** the game's vibration, on the controller or on the phone when there is no controller. Per game; Settings has the default.
- **When to toggle:** off if it is too much or drains the battery faster for you (battery effect not measured yet).
- **What to expect:** in the in-game panel it applies at once, including turning it on in a game that started with it off.
- **Default:** on.

## Button mapping
- **What it does:** one row per Switch button with the controller button that presses it, plus quick face-layout buttons (**Switch (B/A, Y/X)**, **Xbox (A/B, X/Y)**, **Xbox A/B**) that switch A/B/X/Y while keeping shoulder and D-pad assignments intact. Tap a row, then press a button on the controller; it swaps with the one it replaces. **Save** stores it, **Reset to default** drops it. The on-screen controls are not changed. When gamepads are connected, Settings lets you choose **All controllers (default)** or save a mapping bound to a specific controller.
- **When to toggle:** when your controller's layout differs from the game's expectation, or when switching between Xbox-style and Nintendo-style controllers.
- **What to expect:** Settings' **All controllers (default)** and Game settings apply at the next start (a game's own mapping wins over the global default); a controller's own saved mapping applies automatically when that controller connects or during play.

## Button layout
- **What it does:** for Xbox-style layouts. **Off**, **Swap labels for X/Y and A/B** (the on-screen prompts are redrawn), or **Swap labels for X/Y, swap buttons A/B** (prompts for X/Y are redrawn and A and B are swapped by label).
- **Default:** Off. Per game with a **Default** choice that follows Settings.

## Motion sensitivity
- **What it does:** how far the phone's gyro turns the aim. Steps: 10, 20, 30, 40, 50, 60, 75, 100, 125, 150 %. 100 % is the real turn, as on a console. From the next start in Game settings; the in-game panel's slider applies at each step.
- **Default:** 50 %, because a held phone is heavier and less steady than a console.

## Sources

`MainActivity.java` (`buildSettings`), `GameSettings.java`, `TouchControls.java`, `PadPanel.java`, `PadMapUi.java`, `PadOrder.java`, `Prefs.java`, `android/README.md` (Controllers and players, In-game panel).
