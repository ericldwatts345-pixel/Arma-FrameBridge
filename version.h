// The mod's version: the log's first line, the DLL's version resource (dinput8.rc) and the package's version.txt
// (tools/pack_release.sh refuses a package whose version.txt says otherwise).
#define MOD_VERSION "1.0.1 beta (local World 23)"
#define MOD_VERSION_STR "1.0.1 beta (local World 23)\0"
#define MOD_VERSION_RC 1, 0, 1, 0
// the self-update's release number (update.c's marker, FrameBridgeersion.txt's addon_version): one higher each release
#define MOD_VERSION_NUM 2
