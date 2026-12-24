Arma FrameBridge
 Public release v1.0 | Internal 1.0.1 beta | Personal use only

Drag-and-drop installation

1. Close Arma 3 and helper64.exe. In Steam, right-click Arma 3 and choose
   Manage > Browse local files. Find arma3_x64.exe in that folder.

2. If dinput8.dll or FrameBridge is already there, stop. Never overwrite
   another mod's files or merge folders. For a known FrameBridge upgrade,
   move BOTH old items to a new backup folder outside Arma 3 first.
   Manual copying creates no automatic backup or rollback record.

3. Open the ZIP and open "Copy into Arma 3". Drag BOTH items directly
   next to arma3_x64.exe. Leave all other files outside the game.

       Arma 3\arma3_x64.exe
       Arma 3\dinput8.dll
       Arma 3\FrameBridge\helper64.exe

   If dragging from an extracted folder, hold Ctrl to copy. Keep the ZIP.
   To reuse your preferences, copy only your saved FrameBridge\settings.txt
   over the new settings file. Leave old DLLs and source.txt behind.

4. Start 64-bit Arma 3 with BattlEye disabled. Use local single-player or
   the editor. Keep BattlEye off throughout. The proxy checks at startup
   only. Do not use this build on protected servers.
5. Start with Sampling 100%, FSAA and PPAA off. Check arma3dlss.log for
   successful initialization and use F11 to check the effective settings. If automatic
   Sampling is unavailable use Arma's own video settings. Sampling below
   100% requires upscaling. Sampling above 100% disables reconstruction.

The new-install profile requests native DLAA or Native AA, World motion,
2x frame generation, sharpening off, automatic backend and frame cap,
V-Sync on, and recording off. The GPU and drivers determine availability.
The helper may temporarily present real frames alone, including menus.
A missing settings file uses Quality, Full motion, Medium sharpening and
FG off. Empty or invalid records use that recovery profile and are left
untouched. F11 Auto setup recommends settings for this hardware and uses
Full motion. Re-select World after using it if you want the World passes.

Testing

Turn on Capture History in F11. Wait for Ready, close F11, then press
Scroll Lock or Ctrl+Shift+F10 just after a problem. Keep the game focused
until saving completes. A burst can include up to 96 earlier frames,
three following frames and six native images. A recent change in FG can
add up to 12 samples from the prior mode. Capture history is optional and
consumes memory. Switch it off for normal performance measurements.

Look in World24-* in the game folder for capture-status.txt. Only
state=complete confirms the files were written. The limit is 12 history
bursts per run, 12 GiB of diagnostic captures across runs and a 2 GiB free
space reserve. Move old captures elsewhere if necessary. These files can
contain game imagery or chat. Review before sharing. They show real frame
data and inputs to frame generation. To check an interpolated image, pair
the capture with an external high-frame-rate recording of the display.

Ctrl+Shift+F9 requests a smaller detail capture independently of history.
It covers up to three frames of 512-pixel crops. Six detail requests per
run are available. Check the capture status before relying on the files.

Removal and recovery

Close Arma and the helper. Extract the full ZIP outside the game.
Run Uninstall.cmd for the default Steam library. For a different library,
open PowerShell in the extracted folder and use the actual game path.

   .\WorldManager.exe uninstall 'D:\SteamLibrary\steamapps\common\Arma 3'

Uninstall moves the recognized World 24 pair and runtime folder into
WorldBackups. Rollback.cmd can undo the latest manager transaction or
recover an interrupted one. For a different library use

   .\WorldManager.exe rollback 'D:\SteamLibrary\steamapps\common\Arma 3'

Rollback needs the complete extracted package. It restores known files
and saved settings. Extra files stay in the backup. Verify.cmd checks
the extracted package only. To undo a manual upgrade, move the current
pair out of the game and restore both items from your own backup.

The original license and third-party notices are under FrameBridge\licenses.
No permission to publish or redistribute this modification is granted.
