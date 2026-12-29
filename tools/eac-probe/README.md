# eac-probe

Where does Easy Anti-Cheat hook a running EOS game (ELDEN RING NIGHTREIGN,
HELLDIVERS 2)? On FreeBSD, EOS asks EAC's in-game client with
`GetProcAddress(0xE08, "")` and nothing answers: EAC changes none of
kernel32, kernelbase, ntdll or EOS's import table (PLAN.md 103, 106).
`eac_probe.py` shows what EAC changed on a system where the game works
online (Linux with Valve's Proton, a Steam Deck), so the FreeBSD side
knows what to provide.

## Run it

1. Start the game normally from Steam and wait in the main menu (EOS and
   EAC are up there; online works on Linux).
2. In a terminal:

       sudo python3 eac_probe.py --out probe-linux.txt

   It finds the game by its mapped EOS DLL (or pass the Wine process id).
3. Send `probe-linux.txt` back. On FreeBSD the same command gives
   `probe-freebsd.txt` (it reads linprocfs) for a line-by-line comparison.

## What it does

- Reads `/proc/<pid>/maps` and `/proc/<pid>/mem` of the game and the DLL
  files on disk. **It never writes to the game.**
- For kernel32, kernelbase, ntdll and the EOS SDK: compares every
  executable section with the file (after the file's own relocations) and
  prints each changed range with the nearest exported function.
- Prints where EOS's KERNEL32 `GetProcAddress` import points, and the
  executable mappings that are not files (EAC's module is a memfd).

## Risk

Reading a game's memory while EAC runs is something EAC can see. The probe
only reads, once, in the menu; it does not attach or stop the game. Still,
use it in the menu, not in a match, and it is the owner's call whether to
run it on their main account.

Python 3, standard library only.
