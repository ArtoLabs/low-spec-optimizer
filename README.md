# Low-Spec Optimizer

An Unreal Engine 5.3 editor plugin that sets up a project, and the assets you add to it, to run on a graphics card with little video memory (around 4 GB, for example a GeForce GTX 1650).

It only does the low-hanging fruit: a handful of project settings, plus texture and Nanite sizes on assets. It doesn't touch anything else.

## Install

Clone this repository into your project's `Plugins` folder, named `LowSpecOptimizer`:

```bash
cd "/path/to/YourProject"
git clone https://github.com/ArtoLabs/low-spec-optimizer.git Plugins/LowSpecOptimizer
```

Then open the project. Project plugins are on by default, so you don't need to edit the .uproject.

- **C++ project:** Unreal offers to build the plugin when the project opens; say yes. Or build it with your usual build command.
- **Blueprint-only project:** Unreal can't compile plugins for it. Add any C++ class once (Tools > New C++ Class) to turn it into a C++ project, then build.

The compiled files (`Binaries/`, `Intermediate/`) are built inside each project and aren't kept in this repository. To update the plugin later, run `git pull` in `Plugins/LowSpecOptimizer` and rebuild.

Requires Unreal Engine 5.3. It's an editor-only plugin, so nothing from it ends up in a packaged game.

## What happens

When the editor starts, it asks **"Optimize this project for your graphics card?"**. The question lists only the settings that would actually change on your card. It doesn't ask on cards with more than 8 GB of video memory.

**Optimize** changes:

| Setting | Becomes | Where |
| --- | --- | --- |
| Global illumination: Lumen | Screen Space | Project (`Config/DefaultEngine.ini`) |
| Reflections: Lumen | Screen Space | Project |
| Shadows: Virtual Shadow Maps | Shadow Maps | Project |
| Hardware ray tracing (if on) | Off | Project |
| Nanite geometry pool: 512 MB | 256 MB (4 GB cards), 384 MB (6 GB) | Project, `[SystemSettings]`, after a restart |
| Engine scalability: Epic | High (Medium on 3 GB or less) | This editor, for every project on the computer |

It also turns on **shrinking new assets**. From then on, every texture or static mesh added under `Content` (Megascans, Fab, drag-and-drop, imports) is checked a few seconds after it arrives:

- **Textures** bigger than 2048 get **Maximum Texture Size = 2048**. That includes no-mipmap textures such as impostor atlases, which can't stream and so always sit on the card at full size. Data textures are left alone: HDR, float, vector-displacement, nearest-filtered (Pivot Painter), UI and lookup-table textures.
- **Nanite meshes** over 300,000 triangles get their **Keep Triangle Percent** lowered to about 300,000. Meshes with a masked (see-through) material, such as leaves and grass, are left alone, because reducing their cards deletes leaves.

Changed assets are saved, and a notice says how many were shrunk. The full-size source stays inside each asset, so you can raise either value again on any asset.

The plugin is meant for a **new project that you add assets to a few at a time**. It deliberately has no "shrink the whole project" pass. One was tried: going through hundreds of already-imported 8K assets in one editor session runs out of memory, the same as it would by hand, because the editor never unloads assets until it closes. For assets that were already there before the plugin, right-click a few at a time (below).

The other buttons: **Not Now** asks again at the next start. **Don't Ask Again** stops the question; the Tools menu still has it.

Before the first change, `Config/DefaultEngine.ini` is backed up to `Saved/LowSpecOptimizer/Backups/`.

## Menus

- **Tools > Low-Spec Optimizer**
  - *Optimize Project for This Graphics Card...*: the start-up question, any time.
  - *Shrink New Assets Automatically*: on or off.
- **Right-click a few textures or static meshes** > *Shrink for Low Video Memory*: the same as editing them by hand. They're done one at a time, textures first; each one, and everything it pulled in, is unloaded before the next. If free RAM falls below 6 GB, it stops and says so.

The sizes (2048 and 300,000) and both on/off switches are in **Editor Preferences > Plugins > Low-Spec Optimizer**. They're saved per user, per project.

Each changed asset is listed in the Output Log under `LogLowSpecOptimizer`.

## Undo

- **Settings**: Project Settings > Rendering, or copy the backed-up `DefaultEngine.ini` back. Delete the `r.Nanite.Streaming.StreamingPoolSize` line under `[SystemSettings]` to restore the default pool. Scalability is under Settings > Engine Scalability Settings.
- **A texture**: set Maximum Texture Size back to 0.
- **A Nanite mesh**: set Keep Triangle Percent back to 100.
