// Characters imported from other Guitar Hero games (local_docs/87; work in progress on feat/imported-characters).
//
// The launcher converts them from the player's own files into WoR's formats (RecompLauncher's character_import.cpp)
// and writes their pieces (skins, textures, skeletons) into an archive of our own per source game,
// pak\archive\cas_imported_<game>.pak and its .pab, with their definitions in cas_imported_<game>.txt, a mod pack of
// its own each (Mods\imported-<game>). guitar_startup_critical_loads loads the game's archives with the script
// function LoadArchive (sub_82508470); for 'pak\archive\cas_pieces.pak' (no cache) that only registers the archive
// with the archive manager (sub_82507B48, which appends the archive's 44-byte record to the manager's vector at +12).
// Just before that call (0x825084CC), when the path is cas_pieces', each of our archives there is registered the same
// way, first, and its definitions' characters go into the game's lists (below). The manager's vector has the room
// its script function asks for (4) and never grows, so GHWoRImportedArchiveRoomHook adds a record for each of ours
// when the manager is made. Two more hooks keep the game whole with them: the save's checksum
// (GHWoRImportedChecksumHook) and the `_default` animation of their skeletons (GHWoRImportedDefaultAnimHook).
//
// ghwor_imported_characters = false: our archives are not registered (the game as it ships).

#include <rex/cvar.h>
#include <rex/filesystem/vfs.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/system/kernel_state.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>

#include <rex/filesystem.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "imported_scripts.h"
#include "qb_script.h"

REXCVAR_DEFINE_BOOL(ghwor_imported_characters, true, "GHWoR",
                    "Load the characters the launcher imported from other Guitar Hero games (the archive "
                    "pak\\archive\\cas_imported.pak, registered before the game's cas_pieces). false = not loaded");

REXCVAR_DEFINE_STRING(imported_characters_off, "", "GHWoR",
                      "The imported characters left out of the game (the launcher's Mods > Characters): their ids in "
                      "the definitions (GH3_Axel_1, ...), separated by |");

// The archive manager's registration (LoadArchive's call): r3 = the manager, r4 = the archive's path (a C string,
// without ".xen"), r5 = 1 to check the files' names against their descriptions (LoadArchive's
// verify_filenames_match_descs, 1 unless a script says 0). Returns 0 when the archive cannot be used.
REX_IMPORT(__imp__sub_82507B48, RegisterArchive, uint32_t(uint32_t, uint32_t, uint32_t));

namespace {

// Our archives: one per source game (the launcher's character_import.h SourceGames, the menu's kGames order), and
// cas_imported, a development pack's (local_docs/87's prototype).
constexpr const char* kOurArchives[] = {"cas_imported_gh3", "cas_imported_gha", "cas_imported_ghm",
                                        "cas_imported_ghsh", "cas_imported_gh5", "cas_imported_bh",
                                        "cas_imported_ghvh", "cas_imported"};
constexpr char kCasPieces[] = "pak\\archive\\cas_pieces.pak";
// The frame the call's stack starts below the live r1 at (as src/star_power_reverb.cpp's GuestCall).
constexpr uint32_t kCallFrame = 0x80;

uint8_t* GuestBase() {
  rex::system::KernelState* kernel = rex::system::kernel_state();
  return kernel && kernel->memory() ? kernel->memory()->virtual_membase() : nullptr;
}

// The thread's own context, when the hook's r1 is it (src/star_power_reverb.cpp's LiveContext).
PPCContext* LiveContext(PPCRegister& r1) {
  rex::runtime::ThreadState* thread = rex::runtime::ThreadState::Get();
  PPCContext* ctx = thread ? thread->context() : nullptr;
  return ctx && &ctx->r1 == &r1 && r1.u32 > kCallFrame ? ctx : nullptr;
}

// A call of the game's code from a hook (src/star_power_reverb.cpp's GuestCall): on the thread's own context, its
// frames kCallFrame below the live r1, the whole context handed back as it was once the call object is gone (so the
// game's own call that follows gets its registers unchanged).
class GuestCall {
 public:
  explicit GuestCall(PPCContext& live) : live_(live), saved_(live) {}
  ~GuestCall() {
    live_ = saved_;
    live_.fpscr.restoreGuestBits(saved_.fpscr.csr);
  }
  GuestCall(const GuestCall&) = delete;
  GuestCall& operator=(const GuestCall&) = delete;

  template <typename Function, typename... Args>
  uint32_t operator()(const Function& function, uint8_t* base, Args... args) {
    live_.r1.u64 = saved_.r1.u32 - kCallFrame;
    return function(live_, base, args...);
  }

 private:
  PPCContext& live_;
  PPCContext saved_;
};

// Whether the guest's C string at `address` is `text`, ignoring case.
bool GuestStringIs(const uint8_t* base, uint32_t address, const char* text) {
  if (!address) {
    return false;
  }
  const size_t n = std::strlen(text);
  for (size_t i = 0; i <= n; ++i) {
    const char c = static_cast<char>(base[address + i]);
    if (std::tolower(static_cast<unsigned char>(c)) != std::tolower(static_cast<unsigned char>(text[i]))) {
      return false;
    }
  }
  return true;
}

std::atomic<bool> g_done{false};
// The archive manager's records added for ours (GHWoRImportedArchiveRoomHook): 0 when it was made without them.
std::atomic<uint32_t> g_archive_room{0};

// What our profiles add to globaltag_checksum, taken back out of it (GHWoRImportedChecksumHook); set from
// g_pending_checksum_offset only when our profiles will be registered (our register_initial_character_profiles).
std::atomic<uint32_t> g_checksum_offset{0};
uint32_t g_pending_checksum_offset = 0;

// --- the characters' definitions ------------------------------------------------------------------------------------
//
// pak\archive\cas_imported.txt, next to the archive (UTF-8, written by the launcher): a "[character]" line starts one,
// then key=value lines:
//   id             the profile's name and the full body's desc_id (a QBKey of it), unique
//   name           the name the menus show
//   mesh           the full body's model, an archive path without extension (models\GH3\Axel\Axel_1)
//   body_skeleton  its guitar / bass / vocals skeleton, body_skeleton2 its drummer skeleton (skeletons\...)
//   skeleton_id    the skeleton's name for the band member object (unique: the engine names its skeleton by it)
//   like           a WoR profile to take the rest from (instruments, icon, the full body's common settings), e.g.
//                  GH_Rocker_Axel
//   stick_left, stick_right  the drum sticks' bake offsets "x,y,z" (the converter's: the drummer skeleton's
//                  Bone_Guitar_Body / Bone_Guitar_Fret_Pos bind positions minus GH_Drummer_Male's, z negated, the
//                  rule of the game's own <Who>_Drumstick_Offset); without them the like body's are used
//   game, group, variant  where the menus list it (read later; the rocker menu by game, local_docs/87)
//   cloth          the model whose .clt (an archive file, the path + ".clt") moves its hair and clothes
//                  (local_docs/93); cloth_coll_skeleton the capsule list they collide with (cloth_coll_data_male),
//                  cloth_coll_bones the bones of it each piece takes,
//                  "Control_Hair:Bone_Head,Bone_Neck;Control_Torso:Bone_Chest" (12 at most a piece). Without them the
//                  character has no cloth.
//
// Each becomes an entry of CAS_Full_Body (the like profile's full body cloned, its cloth ours or left out, desc_id /
// mesh / skeleton_id / body_skeleton / body_skeleton2 ours) and a profile in one of our arrays imported_profiles_1 .. 8
// (the like profile cloned: name and fullname ours, its appearance's CAS_Full_Body ours, its `locked` field left
// out). Our version of register_initial_character_profiles registers those as the game does its empty
// Preset_Musician_Profiles_Locked, constant and locked: shown unless a profile has a `locked` field
// (is_profile_unlocked), and nothing of it goes into the save.
//
// A save's first word, globaltag_checksum, is a running sum that CharacterProfileInitGlobalTags (sub_821CDC18) adds
// QBKey(name) + QBKey(type) of every registered profile to (the debug category's left out): with a profile more the
// game reads every existing save as damaged ("El contenido de tu progreso está dañado"; its first option, Borrar,
// deletes it), and a save made with them would be damaged for the game without them. Seen on 2026-11-30 (a copy of a
// real save: the full bodies alone load, the profiles alone do not), as Panchovix's GH5 pack had found
// (local_docs/panchovix_gh5_bh_characters/reply_importer_2026-11-30.md). GHWoRImportedChecksumHook takes our
// profiles' QBKey(id) + QBKey("constant") back out of the sum before the script stores it. The full bodies do not
// count: added alone they left the save as it was. They have to be in CAS_Full_Body before BuildCasLookupTables
// (guitar_startup_async_init): added after it, ForEachInCAS (sub_824E0AB0) found no entry for them and the lobby
// crashed on a null struct when the rocker choice was reached.

constexpr uint32_t kGlobalTable = 0x82986970;  // src/script_globals.cpp: the interpreter's globals
constexpr uint8_t kTypeWideString = 4;
constexpr uint8_t kTypeStruct = 10;
constexpr uint8_t kTypeArray = 12;
constexpr uint8_t kTypeName = 13;

struct Character {
  std::map<std::string, std::string> fields;
  std::string Get(const char* key) const {
    auto it = fields.find(key);
    return it == fields.end() ? std::string() : it->second;
  }
};

// A name's QBKey, as the game makes them: lower case, '/' as '\', CRC-32 without the final inversion. Without that
// inversion a key is the CRC's running state, so QbKeyAppend(QbKey(a), b) == QbKey(a + b).
uint32_t QbKeyAppend(uint32_t crc, std::string_view more) {
  for (char c : more) {
    c = c == '/' ? '\\' : c;
    crc ^= uint8_t(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320 : crc >> 1;
    }
  }
  return crc;
}

uint32_t QbKey(std::string_view name) { return QbKeyAppend(0xFFFFFFFF, name); }

// Each character's `<skeleton_id>_default` animation key and its like body's, which the game has in perm_anims
// (GHWoRImportedDefaultAnimHook). Written once at LoadArchive, before any band member exists.
constexpr size_t kMaxDefaultAnims = 1024;
std::pair<uint32_t, uint32_t> g_default_anims[kMaxDefaultAnims];
std::atomic<size_t> g_default_anim_count{0};

std::string Trim(std::string s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
  return s.substr(i);
}

// A file of the game's data (with the overlays), whole; empty when missing or larger than `max`.
std::string ReadGameFile(rex::filesystem::VirtualFileSystem* fs, const char* path, size_t max) {
  rex::filesystem::Entry* entry = fs->ResolvePath(path);
  if (!entry || entry->size() == 0 || entry->size() > max) {
    return {};
  }
  rex::filesystem::File* file = nullptr;
  if (entry->Open(rex::filesystem::FileAccess::kFileReadData, &file) != rex::X_STATUS(0) || !file) {
    return {};
  }
  std::string text(entry->size(), '\0');
  size_t read = 0;
  file->ReadSync(std::span<uint8_t>(reinterpret_cast<uint8_t*>(text.data()), text.size()), 0, &read);
  file->Destroy();
  text.resize(read);
  return text;
}

// An archive's definitions (pak\archive\<archive>.txt) appended to `out`.
void ReadDefinitions(rex::filesystem::VirtualFileSystem* fs, const std::string& archive, std::vector<Character>& out) {
  const std::string text = ReadGameFile(fs, ("game:\\data\\pak\\archive\\" + archive + ".txt").c_str(), 4u << 20);
  size_t at = 0;
  bool in_block = false;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string line = Trim(text.substr(at, end - at));
    at = end + 1;
    if (line.empty() || line[0] == '#') continue;
    if (line == "[character]") {
      out.emplace_back();
      in_block = true;
      continue;
    }
    const size_t eq = line.find('=');
    if (eq == std::string::npos || !in_block) continue;
    out.back().fields[Trim(line.substr(0, eq))] = Trim(line.substr(eq + 1));
  }
}

// Guest memory, big-endian.
uint32_t L32(const uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, base + a, 4);
  return __builtin_bswap32(v);
}
void S32(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + a, &v, 4);
}

// A global's node (src/script_globals.cpp's FindNode: 32768 buckets by the key's low 15 bits, +4 key, +16 next).
uint32_t GlobalNode(const uint8_t* base, uint32_t key) {
  const uint32_t table = L32(base, kGlobalTable);
  if (!table) return 0;
  uint32_t node = L32(base, table + (key & 0x7FFF) * 4);
  for (int guard = 0; node && L32(base, node + 4) != key && guard < 100000; ++guard) {
    node = L32(base, node + 16);
  }
  return node;
}

// An array global's header (+2 the elements' type, +4 their count, +8 the one element or a pointer to them).
uint32_t GlobalArray(const uint8_t* base, std::string_view name) {
  const uint32_t node = GlobalNode(base, QbKey(name));
  return node && base[node + 2] == kTypeArray ? L32(base, node + 12) : 0;
}

std::vector<uint32_t> ArrayStructs(const uint8_t* base, uint32_t array) {
  std::vector<uint32_t> out;
  const uint32_t count = L32(base, array + 4);
  if (!count || base[array + 2] != kTypeStruct) return out;
  if (count == 1) return {L32(base, array + 8)};
  const uint32_t list = L32(base, array + 8);
  for (uint32_t i = 0; i < count; ++i) out.push_back(L32(base, list + 4 * i));
  return out;
}

// A struct's component named `key` (a struct: +4 its first component; a component: +2 type, +4 name, +8 value,
// +12 next).
uint32_t Component(const uint8_t* base, uint32_t s, uint32_t key) {
  for (uint32_t c = L32(base, s + 4), guard = 0; c && guard < 1000; c = L32(base, c + 12), ++guard) {
    if (L32(base, c + 4) == key) return c;
  }
  return 0;
}

// The interpreter's node types for our globals.
constexpr uint8_t kTypeVector = 6;
constexpr uint8_t kTypeScript = 7;

constexpr uint8_t kTypeInteger = 1;

// An imported character's place in "Elige un rockero" (SetRockerMenu), from the definitions.
struct MenuEntry {
  uint32_t id = 0;
  std::string name, game, group, group_name, variant;
};

// An imported character's data for our scripts (SetScriptData).
struct ScriptAlias {
  uint32_t skeleton = 0, like_skeleton = 0;
  bool has_sticks = false;
  float stick_left[3] = {}, stick_right[3] = {};
};

// "x,y,z" into three floats.
bool ParseVector(const std::string& s, float (&v)[3]) {
  const char* p = s.c_str();
  for (int i = 0; i < 3; ++i) {
    char* end = nullptr;
    v[i] = std::strtof(p, &end);
    if (end == p) return false;
    p = end;
    while (*p == ' ' || *p == '\t') ++p;
    if (i < 2 && *p++ != ',') return false;
  }
  return true;
}

// Guest memory for the new structs: one block, used from its start.
class Arena {
 public:
  Arena(uint8_t* base, uint32_t start, uint32_t size) : base_(base), next_(start), end_(start + size) {}
  uint32_t Alloc(uint32_t size) {
    size = (size + 3) & ~3u;
    if (failed_ || end_ - next_ < size) {
      failed_ = true;
      return 0;
    }
    const uint32_t a = next_;
    next_ += size;
    std::memset(base_ + a, 0, size);
    return a;
  }
  bool failed() const { return failed_; }

 private:
  uint8_t* base_;
  uint32_t next_, end_;
  bool failed_ = false;
};

// A copy of a struct whose components are new nodes holding the same values (a substructure stays shared), less the
// components in `drop`; `set` gives a component's new value (and type) by its name, `add` components appended.
struct Override {
  uint32_t key;
  uint8_t type;
  uint32_t value;
};
uint32_t CloneStruct(uint8_t* base, Arena& arena, uint32_t s, const std::vector<uint32_t>& drop,
                     const std::vector<Override>& set) {
  const uint32_t header = arena.Alloc(8);
  if (!header) return 0;
  S32(base, header, L32(base, s));
  uint32_t link = header + 4;
  std::vector<bool> used(set.size(), false);
  for (uint32_t c = L32(base, s + 4), guard = 0; c && guard < 1000; c = L32(base, c + 12), ++guard) {
    const uint32_t key = L32(base, c + 4);
    if (key && std::find(drop.begin(), drop.end(), key) != drop.end()) continue;
    const uint32_t n = arena.Alloc(16);
    if (!n) return 0;
    S32(base, n, L32(base, c));
    S32(base, n + 4, key);
    S32(base, n + 8, L32(base, c + 8));
    for (size_t i = 0; i < set.size(); ++i) {
      if (key && set[i].key == key) {
        base[n + 2] = set[i].type;
        S32(base, n + 8, set[i].value);
        used[i] = true;
      }
    }
    S32(base, link, n);
    link = n + 12;
  }
  for (size_t i = 0; i < set.size(); ++i) {   // a field the original lacks
    if (used[i]) continue;
    const uint32_t n = arena.Alloc(16);
    if (!n) return 0;
    S32(base, n, 0x00010000 | (uint32_t(set[i].type) << 8));
    S32(base, n + 4, set[i].key);
    S32(base, n + 8, set[i].value);
    S32(base, link, n);
    link = n + 12;
  }
  return header;
}

// A new global, a node of the interpreter's table as the game's loaded ones are (+0 00 20 TT 00, +4 its key, +8 its
// file's key, 0 for ours, +12 its value, +16 the next node of the bucket), put first in its bucket once whole.
uint32_t AddGlobal(uint8_t* base, Arena& arena, uint32_t key, uint8_t type, uint32_t value) {
  const uint32_t table = L32(base, kGlobalTable);
  const uint32_t node = table ? arena.Alloc(20) : 0;
  if (!node) return 0;
  S32(base, node, 0x00200000 | (uint32_t(type) << 8));
  S32(base, node + 4, key);
  S32(base, node + 12, value);
  const uint32_t bucket = table + (key & 0x7FFF) * 4;
  S32(base, node + 16, L32(base, bucket));
  std::atomic_thread_fence(std::memory_order_release);
  S32(base, bucket, node);
  return node;
}

// A global's value set (a new global when there is none of that name); false when a global of another type has it.
bool SetGlobal(uint8_t* base, Arena& arena, uint32_t key, uint8_t type, uint32_t value) {
  const uint32_t node = GlobalNode(base, key);
  if (!node) return AddGlobal(base, arena, key, type, value) != 0;
  if (base[node + 2] != type) return false;
  std::atomic_thread_fence(std::memory_order_release);
  S32(base, node + 12, value);
  return true;
}

// The text in guest memory: a C string, or UTF-16 big-endian from UTF-8 (the menus' names).
uint32_t GuestString(uint8_t* base, Arena& arena, const std::string& s) {
  const uint32_t a = arena.Alloc(uint32_t(s.size()) + 1);
  if (a) std::memcpy(base + a, s.c_str(), s.size() + 1);
  return a;
}
uint32_t GuestWideString(uint8_t* base, Arena& arena, const std::string& utf8) {
  std::u16string w;
  for (size_t i = 0; i < utf8.size();) {
    uint32_t c = uint8_t(utf8[i]);
    int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    if (n > 1) c &= (0xFF >> (n + 1));
    for (int k = 1; k < n && i + k < utf8.size(); ++k) c = (c << 6) | (uint8_t(utf8[i + k]) & 0x3F);
    i += n;
    w.push_back(c < 0x10000 ? char16_t(c) : u'?');
  }
  const uint32_t a = arena.Alloc(uint32_t(w.size() + 1) * 2);
  if (!a) return 0;
  for (size_t i = 0; i <= w.size(); ++i) {
    const char16_t ch = i < w.size() ? w[i] : 0;
    base[a + 2 * i] = uint8_t(ch >> 8);
    base[a + 2 * i + 1] = uint8_t(ch);
  }
  return a;
}

// An array global made longer: a new list of the old elements and the new ones (the header written in place).
bool AppendToArray(uint8_t* base, Arena& arena, uint32_t array, const std::vector<uint32_t>& add) {
  std::vector<uint32_t> all = ArrayStructs(base, array);
  if (L32(base, array + 4) && all.empty()) return false;   // an array of something else
  all.insert(all.end(), add.begin(), add.end());
  if (all.size() < 2) {
    base[array + 2] = kTypeStruct;
    S32(base, array + 4, uint32_t(all.size()));
    S32(base, array + 8, all.empty() ? 0 : all[0]);
    return true;
  }
  const uint32_t list = arena.Alloc(4 * uint32_t(all.size()));
  if (!list) return false;
  for (size_t i = 0; i < all.size(); ++i) S32(base, list + 4 * uint32_t(i), all[i]);
  base[array + 2] = kTypeStruct;
  S32(base, array + 8, list);
  S32(base, array + 4, uint32_t(all.size()));
  return true;
}

// An array: the header (+0 00 01 TT 00, +4 the count, +8 the one element or the list) of elements of one type.
uint32_t MakeArray(uint8_t* base, Arena& arena, uint8_t type, const std::vector<uint32_t>& elements,
                   uint32_t empty_word) {
  const uint32_t header = arena.Alloc(12);
  if (!header) return 0;
  if (elements.empty()) {
    S32(base, header, empty_word);
    return header;
  }
  S32(base, header, 0x00010000 | (uint32_t(type) << 8));
  S32(base, header + 4, uint32_t(elements.size()));
  if (elements.size() == 1) {
    S32(base, header + 8, elements[0]);
    return header;
  }
  const uint32_t list = arena.Alloc(4 * uint32_t(elements.size()));
  if (!list) return 0;
  for (size_t i = 0; i < elements.size(); ++i) S32(base, list + 4 * uint32_t(i), elements[i]);
  S32(base, header + 8, list);
  return header;
}
uint32_t MakeStructArray(uint8_t* base, Arena& arena, const std::vector<uint32_t>& structs, uint32_t empty_word) {
  return MakeArray(base, arena, kTypeStruct, structs, empty_word);
}

// cloth_coll_bones from "Control_Hair:Bone_Head,Bone_Neck;Control_Torso:Bone_Chest": [[the controls], [the first
// control's bones], ...] (the game's form, e.g. Lars_1's [[Control_Hair, Control_Leg], [Bone_Head, ...], [...]]).
// 0 when the text holds no control with bones.
uint32_t MakeClothBones(uint8_t* base, Arena& arena, const std::string& text, const std::string& id) {
  std::vector<uint32_t> controls, lists;
  for (size_t a = 0; a <= text.size();) {
    size_t b = text.find(';', a);
    if (b == std::string::npos) b = text.size();
    const std::string group = text.substr(a, b - a);
    a = b + 1;
    const size_t colon = group.find(':');
    if (colon == std::string::npos || colon == 0) continue;
    std::vector<uint32_t> bones;
    for (size_t c = colon + 1; c <= group.size();) {
      size_t d = group.find(',', c);
      if (d == std::string::npos) d = group.size();
      if (d > c) bones.push_back(QbKey(group.substr(c, d - c)));
      c = d + 1;
    }
    if (bones.size() > 12) {   // a piece's collision list holds 12 (sub_82459508's 0x40 records, local_docs/90)
      REXLOG_WARN("[imported characters] '{}': {} collision bones for {}, the first 12 kept", id, bones.size(),
                  group.substr(0, colon));
      bones.resize(12);
    }
    if (bones.empty()) continue;
    const uint32_t list = MakeArray(base, arena, kTypeName, bones, 0);
    if (!list) return 0;
    controls.push_back(QbKey(group.substr(0, colon)));
    lists.push_back(list);
  }
  if (controls.empty()) return 0;
  const uint32_t first = MakeArray(base, arena, kTypeName, controls, 0);
  if (!first) return 0;
  lists.insert(lists.begin(), first);
  return MakeArray(base, arena, kTypeArray, lists, 0);
}

// Our profiles' arrays, imported_profiles_1 .. 8, 64 profiles each at most: one CharacterProfileRegister copies at
// most 64 into a stack vector (sub_821CF258, the 65th crashes at the start; Panchovix's finding). Our version of
// register_initial_character_profiles counts and registers the eight (type constant, category locked), so the game's
// own Preset_Musician_Profiles_Locked stays as it ships.
constexpr int kProfileArrays = 8;
constexpr size_t kProfilesPerArray = 64;
const uint32_t kRegisterProfilesScript = 0x42B9FA1A;  // register_initial_character_profiles

// The definitions into CAS_Full_Body and `profiles` (for imported_profiles_N); the count of characters added.
// `aliases` gets each one's skeleton_id and its like body's (GHWoRImportedArchiveHook makes the global
// imported_skeleton_like of them).
int AddCharacters(uint8_t* base, rex::memory::Memory* memory, const std::vector<Character>& characters,
                  std::vector<ScriptAlias>& aliases, std::vector<uint32_t>& profiles_out,
                  std::vector<MenuEntry>& menu_out) {
  const uint32_t full_body = GlobalArray(base, "CAS_Full_Body");
  const uint32_t ghrockers = GlobalArray(base, "Preset_Musician_Profiles_GHRockers");
  if (!full_body || !ghrockers) {
    REXLOG_WARN("[imported characters] the game's character lists not found: no character added");
    return 0;
  }
  const uint32_t block_size = 0x4000 + 0x2000 * uint32_t(characters.size());
  const uint32_t block = memory->SystemHeapAlloc(block_size);
  if (!block) return 0;
  Arena arena(base, block, block_size);
  const std::vector<uint32_t> bodies = ArrayStructs(base, full_body);
  const std::vector<uint32_t> profiles = ArrayStructs(base, ghrockers);
  const uint32_t k_name = QbKey("name"), k_fullname = QbKey("fullname"), k_appearance = QbKey("appearance");
  const uint32_t k_full = QbKey("CAS_Full_Body"), k_desc = QbKey("desc_id");
  std::vector<uint32_t> new_bodies, new_profiles, new_names;
  int cloth_count = 0;
  std::vector<std::pair<uint32_t, uint32_t>> new_default_anims;
  for (const Character& ch : characters) {
    const std::string id = ch.Get("id"), like = ch.Get("like");
    uint32_t like_profile = 0;
    for (uint32_t p : profiles) {
      const uint32_t c = Component(base, p, k_name);
      if (c && L32(base, c + 8) == QbKey(like)) like_profile = p;
    }
    const uint32_t like_appearance_c = like_profile ? Component(base, like_profile, k_appearance) : 0;
    const uint32_t like_appearance = like_appearance_c ? L32(base, like_appearance_c + 8) : 0;
    const uint32_t like_full_c = like_appearance ? Component(base, like_appearance, k_full) : 0;
    const uint32_t like_desc_c = like_full_c ? Component(base, L32(base, like_full_c + 8), k_desc) : 0;
    const uint32_t like_desc = like_desc_c ? L32(base, like_desc_c + 8) : 0;
    uint32_t like_body = 0;
    for (uint32_t b : bodies) {
      const uint32_t c = Component(base, b, k_desc);
      if (c && L32(base, c + 8) == like_desc) like_body = b;
    }
    if (id.empty() || !like_body) {
      REXLOG_WARN("[imported characters] '{}' left out: its like profile '{}' or its full body not found", id, like);
      continue;
    }
    if (new_profiles.size() == kProfileArrays * kProfilesPerArray) {
      REXLOG_WARN("[imported characters] '{}' and the ones after it left out: {} characters at most", id,
                  kProfileArrays * kProfilesPerArray);
      break;
    }
    // Its cloth (the definition's, a .clt of its own) or none: the like body's would wrap meshes it does not have.
    std::vector<uint32_t> drop = {QbKey("cloth"), QbKey("cloth_coll_skeleton"), QbKey("cloth_coll_bones")};
    std::vector<Override> set = {{k_desc, kTypeName, QbKey(id)},
                                 {QbKey("mesh"), kTypeName, QbKey(ch.Get("mesh"))},
                                 {QbKey("skeleton_id"), kTypeName, QbKey(ch.Get("skeleton_id"))},
                                 {QbKey("body_skeleton"), kTypeName, QbKey(ch.Get("body_skeleton"))},
                                 {QbKey("body_skeleton2"), kTypeName, QbKey(ch.Get("body_skeleton2"))}};
    if (!ch.Get("cloth").empty() && !ch.Get("cloth_coll_skeleton").empty()) {
      const uint32_t bones = MakeClothBones(base, arena, ch.Get("cloth_coll_bones"), id);
      if (bones) {
        drop.clear();
        set.push_back({QbKey("cloth"), kTypeName, QbKey(ch.Get("cloth"))});
        set.push_back({QbKey("cloth_coll_skeleton"), kTypeName, QbKey(ch.Get("cloth_coll_skeleton"))});
        set.push_back({QbKey("cloth_coll_bones"), kTypeArray, bones});
        ++cloth_count;
      } else {
        REXLOG_WARN("[imported characters] '{}': its cloth_coll_bones names no control with bones: no cloth", id);
      }
    }
    const uint32_t body = CloneStruct(base, arena, like_body, drop, set);
    const uint32_t full = arena.Alloc(8 + 16);   // {desc_id = id}
    if (full) {
      S32(base, full, 0x00000100);
      S32(base, full + 4, full + 8);
      S32(base, full + 8, 0x00010000 | (uint32_t(kTypeName) << 8));
      S32(base, full + 12, k_desc);
      S32(base, full + 16, QbKey(id));
    }
    const uint32_t appearance = CloneStruct(base, arena, like_appearance, {}, {{k_full, kTypeStruct, full}});
    const uint32_t name = GuestWideString(base, arena, ch.Get("name").empty() ? id : ch.Get("name"));
    const uint32_t profile = CloneStruct(base, arena, like_profile, {QbKey("locked")},
                                         {{k_name, kTypeName, QbKey(id)},
                                          {k_fullname, kTypeWideString, name},
                                          {k_appearance, kTypeStruct, appearance}});
    if (arena.failed() || !body || !appearance || !profile) {
      REXLOG_WARN("[imported characters] '{}' left out: no guest memory", id);
      break;
    }
    new_bodies.push_back(body);
    new_profiles.push_back(profile);
    menu_out.push_back({QbKey(id), ch.Get("name").empty() ? id : ch.Get("name"),
                        ch.Get("game").empty() ? "other" : ch.Get("game"), ch.Get("group").empty() ? id : ch.Get("group"),
                        ch.Get("group_name"), ch.Get("variant")});
    new_names.push_back(QbKey(id));
    const uint32_t like_skeleton_c = Component(base, like_body, QbKey("skeleton_id"));
    if (like_skeleton_c && !ch.Get("skeleton_id").empty()) {
      new_default_anims.emplace_back(QbKey(ch.Get("skeleton_id") + "_default"),
                                     QbKeyAppend(L32(base, like_skeleton_c + 8), "_default"));
      ScriptAlias a;
      a.skeleton = QbKey(ch.Get("skeleton_id"));
      a.like_skeleton = L32(base, like_skeleton_c + 8);
      a.has_sticks = ParseVector(ch.Get("stick_left"), a.stick_left) && ParseVector(ch.Get("stick_right"), a.stick_right);
      aliases.push_back(a);
    }
    REXLOG_INFO("[imported characters] '{}' ({}): full body {}, like {}{}", id, ch.Get("name"), ch.Get("mesh"), like,
                new_default_anims.empty() || new_default_anims.back().first != QbKey(ch.Get("skeleton_id") + "_default")
                    ? std::string(", no default animation (its like body has no skeleton_id)")
                    : fmt::format(", default animation {:08X} -> {:08X}", new_default_anims.back().first,
                                  new_default_anims.back().second));
  }
  if (new_bodies.empty() || !AppendToArray(base, arena, full_body, new_bodies)) {
    return 0;
  }
  profiles_out = new_profiles;
  if (cloth_count) {
    REXLOG_INFO("[imported characters] {} of them with cloth of their own (a .clt, local_docs/93)", cloth_count);
  }
  // What CharacterProfileInitGlobalTags adds for each of them to the save's checksum, taken out by
  // GHWoRImportedChecksumHook once our registration script is known to be loaded (GHWoRImportedArchiveHook).
  uint32_t offset = 0;
  for (uint32_t name : new_names) offset += name + QbKey("constant");
  g_pending_checksum_offset = offset;
  const size_t anims = std::min(new_default_anims.size(), kMaxDefaultAnims);
  std::copy_n(new_default_anims.begin(), anims, g_default_anims);
  g_default_anim_count.store(anims, std::memory_order_release);
  return int(new_bodies.size());
}

// --- our scripts ---------------------------------------------------------------------------------------------------
//
// src/imported_scripts.cpp: four of the game's scripts changed (from their bytecode as qb.pab put it in memory) and
// ours, compiled from their text in the executable by our QB compiler (src/qb_script.cpp, local_docs/88). A script's
// global node holds at +12 a pointer to [contents checksum, uncompressed size, compressed size, data], the game's own
// in qb.pab (a size equal to the other: stored as it is, as 947 of the game's scripts are); ours is pointed to the
// same way, before any of them runs, or a new node when the game has no script of that name.
//
// For trying scripts without building the game: pak\archive\cas_imported.qbc (the Python compiler's qbc.py in
// local_docs/evidence/88_qb_compiler: "QBC1", a count, then for each script its name's key, its contents checksum, its
// size and its bytecode padded to 4, little-endian) replaces any of them by name, or adds one.
constexpr char kScriptsFile[] = "game:\\data\\pak\\archive\\cas_imported.qbc";

uint32_t LE32(const std::string& s, size_t at) {
  uint32_t v = 0;
  if (at + 4 <= s.size()) std::memcpy(&v, s.data() + at, 4);
  return v;
}

// A struct of components appended one by one: {name = value, ...} in the arena.
class StructBuilder {
 public:
  StructBuilder(uint8_t* base, Arena& arena) : base_(base), arena_(arena), s_(arena.Alloc(8)) {
    if (s_) S32(base_, s_, 0x00000100);
    link_ = s_ + 4;
  }
  void Add(uint32_t name, uint8_t type, uint32_t value) {
    const uint32_t c = s_ ? arena_.Alloc(16) : 0;
    if (!c) return;
    S32(base_, c, 0x00010000 | (uint32_t(type) << 8));
    S32(base_, c + 4, name);
    S32(base_, c + 8, value);
    S32(base_, link_, c);
    link_ = c + 12;
  }
  // A vector component: its value points to [00010000, x, y, z], as the game's loaded structs hold them.
  void AddVector(uint32_t name, const float (&v)[3]) {
    const uint32_t d = arena_.Alloc(16);
    if (!d) return;
    S32(base_, d, 0x00010000);
    for (int i = 0; i < 3; ++i) {
      uint32_t bits;
      std::memcpy(&bits, &v[i], 4);
      S32(base_, d + 4 + 4 * i, bits);
    }
    Add(name, kTypeVector, d);
  }
  uint32_t address() const { return s_; }

 private:
  uint8_t* base_;
  Arena& arena_;
  uint32_t s_, link_;
};

// What our versions of the game's scripts read about the imported characters (empty structs with none):
//   imported_skeleton_like  {our skeleton_id = the like body's skeleton_id}: the scripts that choose by a skeleton's
//                           name (car_drum_stick_transforms' cases)
//   imported_stick_offsets  {our skeleton_id = {left = (x,y,z), right = (x,y,z)}}: the drum sticks' bake offsets the
//                           converter computed (stick_left / stick_right in the definitions), by the game's own rule
//                           (local_docs/87 "The drum sticks' offsets")
//   imported_profiles_1 .. 8 our characters' profiles, 64 each at most (kProfileArrays)
bool SetScriptData(uint8_t* base, rex::memory::Memory* memory, const std::vector<ScriptAlias>& aliases,
                   const std::vector<uint32_t>& profiles) {
  const uint32_t size = 2 * 8 + uint32_t(aliases.size()) * (16 + 16 + 8 + 2 * (16 + 16)) + 2 * 20 +
                        kProfileArrays * (12 + 20) + 4 * uint32_t(profiles.size());
  const uint32_t block = memory->SystemHeapAlloc(size);
  if (!block) return false;
  Arena arena(base, block, size);
  // An empty array as the game's own empty Preset_Musician_Profiles_Locked is.
  const uint32_t locked = GlobalArray(base, "Preset_Musician_Profiles_Locked");
  const uint32_t empty_word = locked && L32(base, locked + 4) == 0 ? L32(base, locked) : 0x00010000;
  for (int n = 0; n < kProfileArrays; ++n) {
    const size_t from = std::min(profiles.size(), n * kProfilesPerArray);
    const size_t to = std::min(profiles.size(), from + kProfilesPerArray);
    const uint32_t array = MakeStructArray(
        base, arena, std::vector<uint32_t>(profiles.begin() + from, profiles.begin() + to), empty_word);
    if (!array || !SetGlobal(base, arena, QbKey(fmt::format("imported_profiles_{}", n + 1)), kTypeArray, array)) {
      return false;
    }
  }
  StructBuilder like(base, arena), sticks(base, arena);
  for (const ScriptAlias& a : aliases) {
    like.Add(a.skeleton, kTypeName, a.like_skeleton);
    if (a.has_sticks) {
      StructBuilder pair(base, arena);
      pair.AddVector(QbKey("left"), a.stick_left);
      pair.AddVector(QbKey("right"), a.stick_right);
      sticks.Add(a.skeleton, kTypeStruct, pair.address());
    }
  }
  return !arena.failed() && SetGlobal(base, arena, QbKey("imported_skeleton_like"), kTypeStruct, like.address()) &&
         SetGlobal(base, arena, QbKey("imported_stick_offsets"), kTypeStruct, sticks.address());
}

// "Elige un rockero" by game (Gustavo's design, local_docs/87): the games in release order, GH WoR first (the game's
// own list), only games with imported characters.
constexpr std::pair<const char*, const char*> kGames[] = {
    {"gh3", "GH III"},       {"gha", "GH Aerosmith"}, {"ghm", "GH Metallica"},  {"ghsh", "GH Smash Hits"},
    {"gh5", "GH5"},          {"bh", "Band Hero"},     {"ghvh", "GH Van Halen"},
};

// The menu's data for our scripts (imported_build_rocker_games and the levels after it):
//   imported_rocker_menu    {wor_text = "GH WoR", games = [{id, text, characters = [{id, text, first, variants =
//                           [{id, text}]}]}]} (texts wide, as the game's fullnames are; first = the first variant's
//                           profile, for the preview)
//   imported_character_ids  {<profile> = 1, ...}: the GH WoR list leaves them out
bool SetRockerMenu(uint8_t* base, rex::memory::Memory* memory, const std::vector<MenuEntry>& entries) {
  const uint32_t size = 4096 + 512 * uint32_t(entries.size());
  const uint32_t block = memory->SystemHeapAlloc(size);
  if (!block) return false;
  Arena arena(base, block, size);
  const uint32_t locked = GlobalArray(base, "Preset_Musician_Profiles_Locked");
  const uint32_t empty_word = locked && L32(base, locked + 4) == 0 ? L32(base, locked) : 0x00010000;
  // Games in kGames' order, then any other in the definitions' order; characters and variants in the definitions'.
  std::vector<std::string> games;
  for (const auto& [id, text] : kGames) {
    for (const MenuEntry& e : entries) {
      if (e.game == id) {
        games.push_back(id);
        break;
      }
    }
  }
  for (const MenuEntry& e : entries) {
    if (std::find(games.begin(), games.end(), e.game) == games.end()) games.push_back(e.game);
  }
  std::vector<uint32_t> game_structs;
  StructBuilder ids(base, arena);
  for (const std::string& game : games) {
    std::vector<std::string> groups;
    for (const MenuEntry& e : entries) {
      if (e.game == game && std::find(groups.begin(), groups.end(), e.group) == groups.end()) groups.push_back(e.group);
    }
    std::vector<uint32_t> character_structs;
    for (const std::string& group : groups) {
      std::vector<uint32_t> variant_structs;
      const MenuEntry* first = nullptr;
      for (const MenuEntry& e : entries) {
        if (e.game != game || e.group != group) continue;
        if (!first) first = &e;
        StructBuilder v(base, arena);
        v.Add(QbKey("id"), kTypeName, e.id);
        v.Add(QbKey("text"), kTypeWideString, GuestWideString(base, arena, e.variant.empty() ? e.name : e.variant));
        variant_structs.push_back(v.address());
        ids.Add(e.id, kTypeInteger, 1);
      }
      StructBuilder c(base, arena);
      c.Add(QbKey("id"), kTypeName, QbKey(game + "_" + group));
      c.Add(QbKey("text"), kTypeWideString, GuestWideString(base, arena, first->group_name.empty() ? group
                                                                                                : first->group_name));
      c.Add(QbKey("first"), kTypeName, first->id);
      c.Add(QbKey("variants"), kTypeArray, MakeStructArray(base, arena, variant_structs, empty_word));
      character_structs.push_back(c.address());
    }
    std::string text = game;
    for (const auto& [id, name] : kGames) {
      if (game == id) text = name;
    }
    StructBuilder g(base, arena);
    g.Add(QbKey("id"), kTypeName, QbKey(game));
    g.Add(QbKey("text"), kTypeWideString, GuestWideString(base, arena, text));
    g.Add(QbKey("characters"), kTypeArray, MakeStructArray(base, arena, character_structs, empty_word));
    game_structs.push_back(g.address());
  }
  StructBuilder menu(base, arena);
  menu.Add(QbKey("wor_text"), kTypeWideString, GuestWideString(base, arena, "GH WoR"));
  menu.Add(QbKey("games"), kTypeArray, MakeStructArray(base, arena, game_structs, empty_word));
  return !arena.failed() && SetGlobal(base, arena, QbKey("imported_rocker_menu"), kTypeStruct, menu.address()) &&
         SetGlobal(base, arena, QbKey("imported_character_ids"), kTypeStruct, ids.address());
}

// A game script's body as qb.pab put it in memory (decompressed); false with `error` when there is none.
bool GameScriptBody(const uint8_t* base, uint32_t key, std::vector<uint8_t>& body, std::string& error) {
  const uint32_t node = GlobalNode(base, key);
  if (!node || base[node + 2] != kTypeScript) {
    error = "the game has no script of that name";
    return false;
  }
  const uint32_t blob = L32(base, node + 12);
  const uint32_t usize = blob ? L32(base, blob + 4) : 0, csize = blob ? L32(base, blob + 8) : 0;
  if (!blob || usize == 0 || usize > (1u << 20) || csize > usize) {
    error = "its block is not qb.pab's";
    return false;
  }
  const std::span<const uint8_t> data(base + blob + 12, csize);
  body = csize < usize ? qb::Lzss(data, usize) : std::vector<uint8_t>(data.begin(), data.end());
  if (body.size() != usize) {
    error = "its body not decompressed";
    return false;
  }
  return true;
}

// The scripts of a cas_imported.qbc (above) into `scripts`, replacing ours by name; false for a damaged file.
bool ReadScriptsFile(const std::string& data, std::vector<qb::Script>& scripts, int& replaced, int& added) {
  if (data.size() < 8 || data.compare(0, 4, "QBC1") != 0) return false;
  const uint32_t count = LE32(data, 4);
  std::vector<qb::Script> file;
  size_t at = 8;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t size = LE32(data, at + 8);
    if (at + 12 + size > data.size() || size > (1u << 20)) return false;
    qb::Script s;
    s.key = LE32(data, at);
    s.checksum = LE32(data, at + 4);
    s.body.assign(data.begin() + at + 12, data.begin() + at + 12 + size);
    file.push_back(std::move(s));
    at += 12 + ((size + 3) & ~3u);
  }
  for (qb::Script& s : file) {
    auto it = std::find_if(scripts.begin(), scripts.end(), [&](const qb::Script& o) { return o.key == s.key; });
    if (it != scripts.end()) {
      s.name = it->name;
      *it = std::move(s);
      ++replaced;
    } else {
      scripts.push_back(std::move(s));
      ++added;
    }
  }
  return true;
}

// Our scripts into the game's globals: the count put in; `loaded` gets their keys.
int LoadScripts(rex::filesystem::VirtualFileSystem* fs, uint8_t* base, rex::memory::Memory* memory,
                std::vector<uint32_t>& loaded) {
  std::vector<qb::Script> scripts;
  std::string error;
  for (std::string_view name : imported_scripts::PatchedScripts()) {
    std::vector<uint8_t> body;
    qb::Script s;
    if (!GameScriptBody(base, qb::Key(name), body, error) || !imported_scripts::Patch(name, body, s, &error)) {
      REXLOG_WARN("[imported characters] the game's {} left as it is: {}", name, error);
      continue;
    }
    scripts.push_back(std::move(s));
  }
  const size_t changed = scripts.size();
  if (!imported_scripts::CompileOwn(scripts, &error)) {
    REXLOG_WARN("[imported characters] our scripts not compiled: {}", error);
  }
  REXLOG_INFO("[imported characters] {} of the game's scripts changed, {} of ours compiled", changed,
              scripts.size() - changed);
  const std::string data = ReadGameFile(fs, kScriptsFile, 16u << 20);
  if (!data.empty()) {
    int replaced = 0, added = 0;
    if (ReadScriptsFile(data, scripts, replaced, added)) {
      REXLOG_INFO("[imported characters] {}: {} scripts replaced, {} added", kScriptsFile, replaced, added);
    } else {
      REXLOG_WARN("[imported characters] {} damaged: not read", kScriptsFile);
    }
  }
  uint32_t need = 0;
  for (const qb::Script& s : scripts) need += 12 + ((uint32_t(s.body.size()) + 3) & ~3u) + 20;
  const uint32_t block = need ? memory->SystemHeapAlloc(need) : 0;
  if (!block) return 0;
  Arena arena(base, block, need);
  int put = 0;
  for (const qb::Script& s : scripts) {
    const uint32_t size = uint32_t(s.body.size());
    const uint32_t blob = arena.Alloc(12 + size);
    if (!blob) break;
    S32(base, blob, s.checksum);
    S32(base, blob + 4, size);
    S32(base, blob + 8, size);
    std::memcpy(base + blob + 12, s.body.data(), size);
    if (SetGlobal(base, arena, s.key, kTypeScript, blob)) {
      ++put;
      loaded.push_back(s.key);
    } else {
      REXLOG_WARN("[imported characters] script {:08X} ({}) left out: a global of another type has its name", s.key,
                  s.name);
    }
  }
  return put;
}

}  // namespace

// [[midasm_hook]] 0x825084CC (hooks/imported_characters.toml; sub_82508470 = LoadArchive, at bl 0x82507B48): r3 the
// archive manager, r4 the path, r5 the check. Our archives are registered first, once, for cas_pieces' call.
void GHWoRImportedArchiveHook(PPCRegister& r1, PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) {
  if (!REXCVAR_GET(ghwor_imported_characters)) {
    return;
  }
  uint8_t* base = GuestBase();
  if (!base || !GuestStringIs(base, r4.u32, kCasPieces) || g_done.exchange(true, std::memory_order_relaxed)) {
    return;
  }
  rex::filesystem::VirtualFileSystem* fs = REX_KERNEL_FS();
  std::vector<std::string> present;
  for (const char* name : kOurArchives) {
    if (fs && fs->ResolvePath("game:\\data\\pak\\archive\\" + std::string(name) + ".pak.xen")) present.push_back(name);
  }
  if (present.empty()) {
    REXLOG_INFO("[imported characters] no pak\\archive\\cas_imported_<game>.pak: no character imported");
    return;
  }
  PPCContext* ctx = LiveContext(r1);
  rex::system::KernelState* kernel = rex::system::kernel_state();
  if (!ctx || !kernel || !kernel->memory()) {
    REXLOG_WARN("[imported characters] no guest context at LoadArchive: our archives not registered");
    return;
  }
  std::vector<Character> characters;
  int registered = 0;
  const uint32_t room = g_archive_room.load(std::memory_order_relaxed);
  for (const std::string& name : present) {
    const std::string archive = "pak\\archive\\" + name + ".pak";
    // The manager's archives: a vector of 44-byte records at +12 (begin, end, capacity end) whose append never grows
    // it: past its capacity it writes over what follows (a crash in the next file lookup, 2026-11-30, with three of
    // ours and cas_pieces after them in the game's 4). Ours go only into the records GHWoRImportedArchiveRoomHook
    // added, so the game's own archives keep theirs.
    const uint32_t begin = L32(base, r3.u32 + 12), end = L32(base, r3.u32 + 16), cap = L32(base, r3.u32 + 20);
    if (uint32_t(registered) >= room || !begin || end < begin || cap < end || cap - end < 44) {
      REXLOG_WARN("[imported characters] {} not registered: no room in the archive manager ({} of {} archives, {} "
                  "added for ours)",
                  archive, begin && end >= begin ? (end - begin) / 44 : 0,
                  begin && cap >= begin ? (cap - begin) / 44 : 0,
                  room);
      continue;
    }
    const uint32_t path = kernel->memory()->SystemHeapAlloc(uint32_t(archive.size() + 1));
    if (!path) {
      REXLOG_WARN("[imported characters] no guest memory for the path: {} not registered", archive);
      continue;
    }
    std::memcpy(base + path, archive.c_str(), archive.size() + 1);
    uint32_t ok = 0;
    {
      GuestCall call(*ctx);
      ok = call(RegisterArchive, base, r3.u32, path, r5.u32);
    }
    if (!ok) {
      REXLOG_WARN("[imported characters] {} refused by the archive manager (an empty or damaged archive)", archive);
      continue;
    }
    ++registered;
    const size_t before = characters.size();
    ReadDefinitions(fs, name, characters);
    REXLOG_INFO("[imported characters] {} registered before cas_pieces, {} characters defined", archive,
                characters.size() - before);
  }
  if (!registered) {
    return;
  }
  // The characters the player switched off in the launcher (imported_characters_off): not added at all.
  {
    const std::string off = REXCVAR_GET(imported_characters_off);
    std::vector<std::string> ids;
    for (size_t a = 0; a <= off.size();) {
      size_t b = off.find('|', a);
      if (b == std::string::npos) b = off.size();
      if (b > a) ids.push_back(off.substr(a, b - a));
      a = b + 1;
    }
    const size_t before = characters.size();
    std::erase_if(characters, [&](const Character& c) {
      return std::find(ids.begin(), ids.end(), c.Get("id")) != ids.end();
    });
    if (characters.size() != before) {
      REXLOG_INFO("[imported characters] {} switched off in the launcher (imported_characters_off)",
                  before - characters.size());
    }
  }
  std::vector<ScriptAlias> aliases;
  std::vector<uint32_t> profiles;
  std::vector<MenuEntry> menu;
  if (characters.empty()) {
    REXLOG_INFO("[imported characters] no definitions: the archives' pieces only");
  } else {
    const int added = AddCharacters(base, kernel->memory(), characters, aliases, profiles, menu);
    REXLOG_INFO("[imported characters] {} of {} characters added to CAS_Full_Body and imported_profiles_1..{}", added,
                characters.size(), kProfileArrays);
  }
  if (!SetScriptData(base, kernel->memory(), aliases, profiles) || !SetRockerMenu(base, kernel->memory(), menu)) {
    REXLOG_WARN("[imported characters] the data for our scripts not made: our scripts not loaded");
    return;
  }
  std::vector<uint32_t> loaded;
  const int scripts = LoadScripts(fs, base, kernel->memory(), loaded);
  REXLOG_INFO("[imported characters] {} scripts of ours loaded, {} skeleton aliases, {} drum stick offsets", scripts,
              aliases.size(),
              std::count_if(aliases.begin(), aliases.end(), [](const ScriptAlias& a) { return a.has_sticks; }));
  // Our profiles are registered by our register_initial_character_profiles only: without it nothing of theirs goes
  // into the save's checksum, so nothing is taken out of it either.
  if (std::find(loaded.begin(), loaded.end(), kRegisterProfilesScript) != loaded.end()) {
    g_checksum_offset.store(g_pending_checksum_offset, std::memory_order_release);
  } else if (!profiles.empty()) {
    REXLOG_WARN("[imported characters] register_initial_character_profiles not changed: our {} characters not listed",
                profiles.size());
  }
}

// [[midasm_hook]] 0x82509044 (hooks/imported_characters.toml; sub_82508FC0, the script function that makes the archive
// manager, at bl 0x825087C8): r4 = the archives it makes room for (its first parameter, 4 by default; the reserve,
// sub_825087C8, sizes only the archives' vector by it, 44 bytes each, and the vector never grows afterwards). The
// game had 1 registered when cas_pieces came; ours get records of their own on top of the game's 4.
void GHWoRImportedArchiveRoomHook(PPCRegister& r4) {
  if (!REXCVAR_GET(ghwor_imported_characters)) {
    return;
  }
  constexpr uint32_t kOurs = uint32_t(std::size(kOurArchives));
  REXLOG_INFO("[imported characters] the archive manager made for {} archives: the game's {} and {} of ours",
              r4.u32 + kOurs, r4.u32, kOurs);
  r4.u64 = r4.u32 + kOurs;
  g_archive_room.store(kOurs, std::memory_order_relaxed);
}

// [[midasm_hook]] 0x821CDD18 (hooks/imported_characters.toml; CharacterProfileInitGlobalTags, sub_821CDC18, at mr
// r3,r26): r30 = globaltag_checksum with every registered profile's name and type added (the debug category's left
// out), just before the script gets it back. Our profiles' part is taken out, so a save is the same with or without
// the imported characters.
void GHWoRImportedChecksumHook(PPCRegister& r30) {
  const uint32_t offset = g_checksum_offset.load(std::memory_order_acquire);
  if (offset != 0) {
    r30.u64 = uint32_t(r30.u32 - offset);
  }
}

// [[midasm_hook]] 0x8243C1EC (hooks/imported_characters.toml; sub_8243C138, at stw r10,0(r31)): an anim tree whose
// animation was not found falls back to its skeleton's name + "_default" (r10, and r4 for the lookup that follows),
// and sub_8243C280 dereferences the result without a check. Our skeleton ids have none in perm_anims (a crash at lr
// 8243C2E0 in the lobby's song start, 2026-11-30): they take their like body's, which the game has.
void GHWoRImportedDefaultAnimHook(PPCRegister& r4, PPCRegister& r10) {
  const size_t count = g_default_anim_count.load(std::memory_order_acquire);
  for (size_t i = 0; i < count; ++i) {
    if (g_default_anims[i].first == r10.u32) {
      r10.u64 = g_default_anims[i].second;
      r4.u64 = g_default_anims[i].second;
      return;
    }
  }
}
