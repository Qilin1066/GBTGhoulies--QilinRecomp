// What a locked room asks of the player (comfort.room_rules), as the game's
// signs say it, for the menu to put into words. No game memory here:
// host/room_rules.cpp reads it.
#pragma once
#include <cstdint>

namespace qilin {

struct RoomRule {
    uint32_t kind = 0;    // the game's own number of the rule (kRoomRuleKinds of them)
    int32_t number = -1;  // what is still to do or left, as the game's sign has it (seconds for a time); -1: none
    uint32_t ghoul = 0;   // the kind of ghoul it is about ("objTag_Actor_..."); 0: none
    bool operator==(const RoomRule&) const = default;
};
inline constexpr uint32_t kRoomRuleKinds = 19;

// Its words: {0} the number, {1} the ghoul. Nothing for a kind that asks nothing.
inline const char* room_rule_words(const RoomRule& r) {
    switch (r.kind) {
        case 0: return "Defeat every ghoul";
        case 1: return "Find the key: it is hidden in something here";
        case 2: case 13: return "Defeat them all: {1}";
        case 3: case 18: return "Defeat {0} more: {1}";
        case 4: return "Time left: {0}";
        case 5: return "Hold out for {0}";
        case 7: return "Defeat none of these: {1}";
        case 8: return r.ghoul ? "Never defeat the same kind twice running. The last: {1}" : "Never defeat the same kind twice running";
        case 9: return "Hurt ghouls with weapons only";
        case 10: return "Use no weapons";
        case 11: return "Don't get hit";
        case 12: return "Don't damage the room or anything in it";
        case 14: return "Defeat {0} more ghouls";
        case 15: return "Defeat the ghoul that has the key";
        case 16: return "Attacks left: {0}";
        case 17: return "Defeat no ghoul";
        default: return nullptr;
    }
}
inline bool room_rule_timed(const RoomRule& r) { return r.kind == 4 || r.kind == 5; }
// Whether breaking it brings the Grim Reaper; the others are what opens the doors.
inline bool room_rule_forbids(const RoomRule& r) { return r.kind == 4 || (r.kind >= 7 && r.kind <= 12) || r.kind == 16 || r.kind == 17; }

// The kinds of actors that rules are about, by their numbers in the game.
inline const char* ghoul_name(uint32_t actor) {
    switch (actor) {
        case 2: case 3: return "Baron";
        case 12: return "Ghouly Amber";
        case 16: return "Haunted chair";
        case 17: return "Haunted coat";
        case 18: case 19: return "Haunted door";
        case 20: return "Haunted picture";
        case 21: return "Haunted TV";
        case 22: return "Hunchback";
        case 23: case 24: case 29: return "Imp";
        case 25: return "Fire imp";
        case 26: return "Flying imp";
        case 27: case 28: return "Ninja imp";
        case 30: return "Clyde and Jessie";
        case 31: return "Medusa";
        case 34: return "Mummy";
        case 35: return "Cursed mummy";
        case 36: return "Pirate";
        case 37: return "The pirates' leader";
        case 52: case 53: return "Skeleton";
        case 54: return "Spider";
        case 56: return "Vampire";
        case 57: return "Vampire chicken";
        case 58: return "Warlock";
        case 59: return "Worm";
        case 60: return "Zombie";
        default: return "Ghoul";
    }
}
}  // namespace qilin
