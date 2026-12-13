// The one table of Papyrus names the risk rules (RISK_SPEC.md) treat specially. Included by Risks.cpp (twice, with different
// macro definitions) and read by tools/gen_vanilla_door_signals.py, which applies the same script rules to the vanilla catalogue.
// Case-insensitive; in a script pattern '*' matches any run of characters.
//
// RISK_SCRIPT(Class, pattern):
//   Benign  - does nothing a redirect could break (followers are kept out, activation is blocked ...): never reported.
//   Lock    - only matters for the door's lock state: reported as "low" on a door, never as a trigger.
//   Noise   - belongs to a trigger that every house, bookshelf, music or light has: never reported as a trigger or a door script.
// RISK_EVENT(Class, name): the script events worth listing, read from the script's type info.
//   Activation - the script runs when the door is used (a redirect changes what happens next): a door script with one is "high".
//   Other      - listed, but a door script that has only these is "medium".

RISK_SCRIPT(Benign, "DefaultNoFollowDoorScript")
RISK_SCRIPT(Benign, "defaultNoEnemiesFollowDoorScript")
RISK_SCRIPT(Benign, "*NoFollow*")
RISK_SCRIPT(Benign, "defaultBlockActivation")
RISK_SCRIPT(Benign, "defaultBlockFollowerActivation")

RISK_SCRIPT(Lock, "CWLockDuringSiegeScript")
RISK_SCRIPT(Lock, "defaultunlockonload")

RISK_SCRIPT(Noise, "PlayerBookShelf*")
RISK_SCRIPT(Noise, "BYOH*")
RISK_SCRIPT(Noise, "*Music*")
RISK_SCRIPT(Noise, "FXCamera*")
RISK_SCRIPT(Noise, "*Light*")

RISK_EVENT(Activation, "OnActivate")
RISK_EVENT(Activation, "OnOpen")
RISK_EVENT(Activation, "OnClose")
RISK_EVENT(Activation, "OnLockStateChanged")
RISK_EVENT(Other, "OnTriggerEnter")
RISK_EVENT(Other, "OnTriggerLeave")
RISK_EVENT(Other, "OnTrigger")
RISK_EVENT(Other, "OnCellLoad")
RISK_EVENT(Other, "OnCellAttach")
RISK_EVENT(Other, "OnCellDetach")
RISK_EVENT(Other, "OnLoad")
RISK_EVENT(Other, "OnUnload")
RISK_EVENT(Other, "OnReset")
RISK_EVENT(Other, "OnLocationChange")
