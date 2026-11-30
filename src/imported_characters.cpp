// Characters imported from other Guitar Hero games (local_docs/87; work in progress on feat/imported-characters).
//
// The launcher converts them from the player's own files into WoR's formats and writes their pieces (skins, textures,
// skeletons) into an archive of our own, pak\archive\cas_imported.pak and its .pab, in the game data's overlay.
// guitar_startup_critical_loads loads the game's archives with the script function LoadArchive (sub_82508470); for
// 'pak\archive\cas_pieces.pak' (no cache) that only registers the archive with the archive manager (sub_82507B48,
// which appends the archive's 44-byte record to the manager's vector at +12). Just before that call (0x825084CC),
// when the path is cas_pieces' and our archive exists, ours is registered the same way, first, and the characters of
// pak\archive\cas_imported.txt go into the game's lists (below). Two more hooks keep the game whole with them: the
// save's checksum (GHWoRImportedChecksumHook) and the `_default` animation of their skeletons
// (GHWoRImportedDefaultAnimHook).
//
// ghwor_imported_characters = false: our archive is not registered (the game as it ships).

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
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

REXCVAR_DEFINE_BOOL(ghwor_imported_characters, true, "GHWoR",
                    "Load the characters the launcher imported from other Guitar Hero games (the archive "
                    "pak\\archive\\cas_imported.pak, registered before the game's cas_pieces). false = not loaded");

// The archive manager's registration (LoadArchive's call): r3 = the manager, r4 = the archive's path (a C string,
// without ".xen"), r5 = 1 to check the files' names against their descriptions (LoadArchive's
// verify_filenames_match_descs, 1 unless a script says 0). Returns 0 when the archive cannot be used.
REX_IMPORT(__imp__sub_82507B48, RegisterArchive, uint32_t(uint32_t, uint32_t, uint32_t));

namespace {

constexpr char kOurArchive[] = "pak\\archive\\cas_imported.pak";
constexpr char kOurArchiveFile[] = "game:\\data\\pak\\archive\\cas_imported.pak.xen";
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

// What our profiles add to globaltag_checksum, taken back out of it (GHWoRImportedChecksumHook).
std::atomic<uint32_t> g_checksum_offset{0};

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
//   game, group, variant  where the menus list it (read later; the rocker menu by game, local_docs/87)
//
// Each becomes an entry of CAS_Full_Body (the like profile's full body cloned, its cloth left out, desc_id / mesh /
// skeleton_id / body_skeleton / body_skeleton2 ours) and a profile in Preset_Musician_Profiles_Locked (the like profile
// cloned: name and fullname ours, its appearance's CAS_Full_Body ours). Preset_Musician_Profiles_Locked is empty in the
// game and register_initial_character_profiles registers it as constant and locked: shown unless a profile has a
// `locked` field (is_profile_unlocked), and nothing of it goes into the save.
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

constexpr char kDefinitionsFile[] = "game:\\data\\pak\\archive\\cas_imported.txt";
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

std::vector<Character> ReadDefinitions(rex::filesystem::VirtualFileSystem* fs) {
  std::vector<Character> out;
  rex::filesystem::Entry* entry = fs->ResolvePath(kDefinitionsFile);
  if (!entry || entry->size() == 0 || entry->size() > (4u << 20)) {
    return out;
  }
  rex::filesystem::File* file = nullptr;
  if (entry->Open(rex::filesystem::FileAccess::kFileReadData, &file) != rex::X_STATUS(0) || !file) {
    return out;
  }
  std::string text(entry->size(), '\0');
  size_t read = 0;
  file->ReadSync(std::span<uint8_t>(reinterpret_cast<uint8_t*>(text.data()), text.size()), 0, &read);
  file->Destroy();
  text.resize(read);
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string line = Trim(text.substr(at, end - at));
    at = end + 1;
    if (line.empty() || line[0] == '#') continue;
    if (line == "[character]") {
      out.emplace_back();
      continue;
    }
    const size_t eq = line.find('=');
    if (eq == std::string::npos || out.empty()) continue;
    out.back().fields[Trim(line.substr(0, eq))] = Trim(line.substr(eq + 1));
  }
  return out;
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

// The definitions into CAS_Full_Body and Preset_Musician_Profiles_Locked; the count of characters added.
int AddCharacters(uint8_t* base, rex::memory::Memory* memory, const std::vector<Character>& characters) {
  const uint32_t full_body = GlobalArray(base, "CAS_Full_Body");
  const uint32_t ghrockers = GlobalArray(base, "Preset_Musician_Profiles_GHRockers");
  const uint32_t locked = GlobalArray(base, "Preset_Musician_Profiles_Locked");
  if (!full_body || !ghrockers || !locked) {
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
    const uint32_t body = CloneStruct(
        base, arena, like_body, {QbKey("cloth"), QbKey("cloth_coll_skeleton"), QbKey("cloth_coll_bones")},
        {{k_desc, kTypeName, QbKey(id)},
         {QbKey("mesh"), kTypeName, QbKey(ch.Get("mesh"))},
         {QbKey("skeleton_id"), kTypeName, QbKey(ch.Get("skeleton_id"))},
         {QbKey("body_skeleton"), kTypeName, QbKey(ch.Get("body_skeleton"))},
         {QbKey("body_skeleton2"), kTypeName, QbKey(ch.Get("body_skeleton2"))}});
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
    new_names.push_back(QbKey(id));
    const uint32_t like_skeleton_c = Component(base, like_body, QbKey("skeleton_id"));
    if (like_skeleton_c && !ch.Get("skeleton_id").empty()) {
      new_default_anims.emplace_back(QbKey(ch.Get("skeleton_id") + "_default"),
                                     QbKeyAppend(L32(base, like_skeleton_c + 8), "_default"));
    }
    REXLOG_INFO("[imported characters] '{}' ({}): full body {}, like {}{}", id, ch.Get("name"), ch.Get("mesh"), like,
                new_default_anims.empty() || new_default_anims.back().first != QbKey(ch.Get("skeleton_id") + "_default")
                    ? std::string(", no default animation (its like body has no skeleton_id)")
                    : fmt::format(", default animation {:08X} -> {:08X}", new_default_anims.back().first,
                                  new_default_anims.back().second));
  }
  if (new_bodies.empty() || !AppendToArray(base, arena, full_body, new_bodies) ||
      !AppendToArray(base, arena, locked, new_profiles)) {
    return 0;
  }
  // What CharacterProfileInitGlobalTags adds for each of them to the save's checksum (GHWoRImportedChecksumHook).
  uint32_t offset = 0;
  for (uint32_t name : new_names) offset += name + QbKey("constant");
  g_checksum_offset.store(offset, std::memory_order_release);
  const size_t anims = std::min(new_default_anims.size(), kMaxDefaultAnims);
  std::copy_n(new_default_anims.begin(), anims, g_default_anims);
  g_default_anim_count.store(anims, std::memory_order_release);
  return int(new_bodies.size());
}

}  // namespace

// [[midasm_hook]] 0x825084CC (hooks/imported_characters.toml; sub_82508470 = LoadArchive, at bl 0x82507B48): r3 the
// archive manager, r4 the path, r5 the check. Our archive is registered first, once, for cas_pieces' call.
void GHWoRImportedArchiveHook(PPCRegister& r1, PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) {
  if (!REXCVAR_GET(ghwor_imported_characters)) {
    return;
  }
  uint8_t* base = GuestBase();
  if (!base || !GuestStringIs(base, r4.u32, kCasPieces) || g_done.exchange(true, std::memory_order_relaxed)) {
    return;
  }
  rex::filesystem::VirtualFileSystem* fs = REX_KERNEL_FS();
  if (!fs || !fs->ResolvePath(kOurArchiveFile)) {
    REXLOG_INFO("[imported characters] no {}: no character imported", kOurArchive);
    return;
  }
  PPCContext* ctx = LiveContext(r1);
  rex::system::KernelState* kernel = rex::system::kernel_state();
  if (!ctx || !kernel || !kernel->memory()) {
    REXLOG_WARN("[imported characters] no guest context at LoadArchive: {} not registered", kOurArchive);
    return;
  }
  const uint32_t path = kernel->memory()->SystemHeapAlloc(sizeof(kOurArchive));
  if (!path) {
    REXLOG_WARN("[imported characters] no guest memory for the path: {} not registered", kOurArchive);
    return;
  }
  std::memcpy(base + path, kOurArchive, sizeof(kOurArchive));
  uint32_t ok = 0;
  {
    GuestCall call(*ctx);
    ok = call(RegisterArchive, base, r3.u32, path, r5.u32);
  }
  if (!ok) {
    REXLOG_WARN("[imported characters] {} refused by the archive manager (an empty or damaged archive)", kOurArchive);
    return;
  }
  REXLOG_INFO("[imported characters] {} registered before cas_pieces", kOurArchive);
  const std::vector<Character> characters = ReadDefinitions(fs);
  if (characters.empty()) {
    REXLOG_INFO("[imported characters] no definitions ({}): the archive's pieces only", kDefinitionsFile);
    return;
  }
  const int added = AddCharacters(base, kernel->memory(), characters);
  REXLOG_INFO("[imported characters] {} of {} characters added to CAS_Full_Body and Preset_Musician_Profiles_Locked",
              added, characters.size());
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
