Arma 3 upscaling and frame generation
World 24 | Public release v1.0 | Internal 1.0.1 beta | Personal use only

Install and upgrade

1. Exit Arma 3 and the helper. Extract this ZIP to a new folder outside
   the game. Keep the extracted folder for repair, rollback and removal.
2. Run Verify.cmd, then Install.cmd. For another Steam library, open
   PowerShell in this folder and supply the actual game directory.

   .\WorldManager.exe install 'D:\SteamLibrary\steamapps\common\Arma 3'

   The manager checks the package, stages everything in the game folder,
   and checks the files again after activation. It recognizes the local
   preceding supported and current pairs by hash and stops for an unknown proxy, a mixed
   pair or an unrelated FrameBridge. It keeps your settings.txt and moves
   the old pair, extra files and Workshop metadata into WorldBackups.
   Changes require write access to the game directory. It never replaces
   dinput8.dll.old, deletes backups, or enrolls you in Workshop updates.

3. Start 64-bit Arma 3 with BattlEye disabled. Use local single-player or
   the editor. Keep BattlEye off throughout. The proxy checks at startup
   only. Do not use this build on protected servers.
4. Start with Sampling 100%, FSAA and PPAA off. Check arma3dlss.log for
   World 24 and use F11 to check the effective settings. If automatic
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
bursts per run, 12 GiB of World 24 captures across runs and a 2 GiB free
space reserve. Move old captures elsewhere if necessary. These files can
contain game imagery or chat. Review before sharing. They show real frame
data and inputs to frame generation. To check an interpolated image, pair
the capture with an external high-frame-rate recording of the display.

Ctrl+Shift+F9 requests a smaller detail capture independently of history.
It covers up to three frames of 512-pixel crops. Six detail requests per
run are available. Check the capture status before relying on the files.

Removal and recovery

Close the game. Run Uninstall.cmd to move this World 24 pair and the
whole runtime folder into WorldBackups. Run Rollback.cmd to undo the
most recent completed transaction, including an uninstall. After an
interruption, Rollback first repairs the pending transaction. Keep Arma
closed until verification succeeds. Retain the backup named in the log.
For another library, use the same folder argument as during installation.

   .\WorldManager.exe rollback 'D:\SteamLibrary\steamapps\common\Arma 3'
   .\WorldManager.exe uninstall 'D:\SteamLibrary\steamapps\common\Arma 3'

Rollback stages only the known binaries, licensed components and saved
settings. Other files stay in the backup. A rollback to the preceding supported build omits the
old uninstall script and Workshop marker. It retains the original files
in the backup. Keep using this package's manager for a future upgrade.

Manual alternative

With Arma closed, verify SHA256SUMS.txt, then move both dinput8.dll and
FrameBridge to an empty backup folder outside the game. Stop if another
mod owns the proxy. Copy the whole Payload\FrameBridge directory next to
arma3_x64.exe. Restore just your saved FrameBridge\settings.txt if wanted.
Copy Payload\dinput8.dll last. Never merge folders or restore a Workshop
source.txt. For manual removal move both items to a fresh backup folder.

The original license and third-party notices are under FrameBridge\licenses.
No permission to publish or redistribute this modification is granted.
