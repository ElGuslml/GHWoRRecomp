// The imported characters' scripts (imported_scripts.h). The game's are changed on their text from qb::Source:
// a line we look for is written here with names, as a person reads the script, and found through qb::CanonicalLine
// (names become keys); our lines go before or after it and the whole is compiled again. The same edits as
// local_docs/evidence/88_qb_compiler/make_imported_scripts.py, whose output qb_script_test compares with these.

#include "imported_scripts.h"

#include <algorithm>
#include <optional>

namespace imported_scripts {
namespace {

// A script's text as lines, a line looked for by its words (names or keys alike).
class Text {
 public:
  explicit Text(std::string_view source) {
    for (size_t a = 0; a <= source.size();) {
      size_t b = source.find('\n', a);
      if (b == std::string_view::npos) b = source.size();
      lines_.emplace_back(source.substr(a, b - a));
      a = b + 1;
    }
  }

  // Line i is `line`, or starts with `line`'s words (`prefix`).
  bool Is(size_t i, std::string_view line, bool prefix = false) const {
    if (i >= lines_.size()) return false;
    const std::string want = qb::CanonicalLine(line), have = qb::CanonicalLine(lines_[i]);
    return have == want || (prefix && have.size() > want.size() && have.compare(0, want.size(), want) == 0 &&
                            have[want.size()] == ' ');
  }

  // The first line at `from` or after it that Is `line`.
  std::optional<size_t> Find(std::string_view line, size_t from = 0, bool prefix = false) const {
    for (size_t i = from; i < lines_.size(); ++i) {
      if (Is(i, line, prefix)) return i;
    }
    return std::nullopt;
  }

  void Insert(size_t at, std::string_view block) {
    std::vector<std::string> add;
    for (size_t a = 0; a <= block.size();) {
      size_t b = block.find('\n', a);
      if (b == std::string_view::npos) b = block.size();
      add.emplace_back(block.substr(a, b - a));
      a = b + 1;
    }
    lines_.insert(lines_.begin() + std::min(at, lines_.size()), add.begin(), add.end());
  }

  std::string& operator[](size_t i) { return lines_[i]; }
  size_t size() const { return lines_.size(); }

  std::string Joined() const {
    std::string s;
    for (size_t i = 0; i < lines_.size(); ++i) s += (i ? "\n" : "") + lines_[i];
    return s;
  }

 private:
  std::vector<std::string> lines_;
};

struct Missing {
  std::string line;
};

size_t Need(std::optional<size_t> at, std::string_view line) {
  if (!at) throw Missing{std::string(line)};
  return *at;
}

// --- cas_drum_stick_bake_transforms (scripts/create_a_rocker/car_drum_stick_transforms.qb) ----------------------------
// The sticks' bake offsets are chosen by the skeleton's name: an imported character's own (the converter computes them
// from its skeleton by the game's rule, local_docs/87), else its like body's through the alias.
constexpr std::string_view kSticks = R"qb(// Imported characters (src/imported_characters.cpp): their own drum stick offsets, computed by the converter
// from their skeleton by the game's rule (local_docs/87), or their like body's sticks through the alias.
if StructureContains structure = $imported_stick_offsets <skeletonname>
    stick_offsets = ( ( $imported_stick_offsets ) . <skeletonname> )
    if ( <material_index> = 0 )
        Obj_BakeTransform material = <material> geom = <part> pos = ( <stick_offsets> . left ) orientation = (0.0,0.0,0.0)
    else
        Obj_BakeTransform material = <material> geom = <part> pos = ( <stick_offsets> . right ) orientation = (0.0,0.0,0.0)
    endif
    return
endif
if StructureContains structure = $imported_skeleton_like <skeletonname>
    skeletonname = ( ( $imported_skeleton_like ) . <skeletonname> )
endif)qb";

void PatchSticks(Text& t) {
  const size_t i = Need(t.Find("Skeleton_GetSkeletonName"), "Skeleton_GetSkeletonName");
  t.Insert(i + 1, kSticks);
}

// --- create_band_member ---------------------------------------------------------------------------------------------
// The drummer difference animations (GH_Rocker_Lars / FrankenRocker / Axel_Drummer_D) are chosen by the skeleton's
// name: an imported character's like body chooses for it; the skeleton keeps its own name.
constexpr std::string_view kDiffSkeleton = R"qb(    // Imported characters (src/imported_characters.cpp): their like body's drummer difference animation.
    diff_skeleton = <skeleton_id>
    if StructureContains structure = $imported_skeleton_like <skeleton_id>
        diff_skeleton = ( ( $imported_skeleton_like ) . <skeleton_id> )
    endif)qb";

void PatchBandMember(Text& t) {
  constexpr std::string_view kLars = "if ( ( <skeleton_id> = gh_rocker_lars_1 )";
  constexpr std::string_view kEnd = "printf struct{\"Backing up bones\"}";
  const size_t lars = Need(t.Find(kLars, 0, true), kLars);
  const size_t end = Need(t.Find(kEnd, lars, true), kEnd);
  // In the three choices (each "if ( ( <skeleton_id> = ... ) OR ( <skeleton_id> = ... ) ... )"), <skeleton_id> as
  // the compared value becomes <diff_skeleton>.
  const std::string skeleton = qb::CanonicalLine("<skeleton_id>"), diff = qb::CanonicalLine("<diff_skeleton>");
  int changed = 0;
  for (size_t i = lars; i < end; ++i) {
    if (!t.Is(i, "if ( ( <skeleton_id> =", true)) continue;
    std::string line = qb::CanonicalLine(t[i]);
    const std::string from = skeleton + " = ", to = diff + " = ";
    for (size_t at = line.find(from); at != std::string::npos; at = line.find(from, at + to.size())) {
      line.replace(at, from.size(), to);
    }
    t[i] = line;
    ++changed;
  }
  if (changed != 3) throw Missing{"the three drummer difference choices (" + std::to_string(changed) + " found)"};
  t.Insert(lars, kDiffSkeleton);
}

// --- register_initial_character_profiles ---------------------------------------------------------------------------
// Our eight arrays (src/imported_characters.cpp, 64 profiles each: one CharacterProfileRegister copies 64 at most)
// counted in max_profiles and registered as the game's empty Preset_Musician_Profiles_Locked is. The C++ always makes
// the eight (empty ones too).
constexpr int kArrays = 8;

void PatchRegister(Text& t) {
  constexpr std::string_view kDebug = "GetArraySize struct{$Preset_Musician_Profiles_Debug}";
  constexpr std::string_view kSum = "num_profiles = ( <array_size> + <num_profiles> )";
  constexpr std::string_view kLocked =
      "CharacterProfileRegister struct{type=constant,category=locked,profiles=$Preset_Musician_Profiles_Locked,"
      "character_id_callback=agora_character_id_callback}";
  size_t i = Need(t.Find(kDebug), kDebug);
  if (!t.Is(i + 1, kSum)) throw Missing{std::string(kSum)};
  std::string count = "// Imported characters (src/imported_characters.cpp): our profiles' arrays.";
  for (int n = 1; n <= kArrays; ++n) {
    count += "\nGetArraySize struct{$imported_profiles_" + std::to_string(n) + "}\n" + std::string(kSum);
  }
  t.Insert(i + 2, count);
  i = Need(t.Find(kLocked), kLocked);
  std::string reg = "// Imported characters: registered as the game's own Preset_Musician_Profiles_Locked.";
  for (int n = 1; n <= kArrays; ++n) {
    reg += "\nCharacterProfileRegister struct{type=constant,category=locked,profiles=$imported_profiles_" +
           std::to_string(n) + ",character_id_callback=agora_character_id_callback}";
  }
  t.Insert(i + 1, reg);
}

// --- band_lobby_build_select_rocker_submenu ("Elige un rockero") ----------------------------------------------------
// With imported characters it opens our games level (kOwnScripts); with wor_list (its "GH WoR" element) the game's
// own list without the imported characters, whose back goes to the games level.
constexpr std::string_view kGamesFirst = R"qb(// Imported characters (imported_menu.q): the games level first.
if NOT GotParam struct{wor_list}
    if imported_rocker_menu_has_games
        imported_build_rocker_games player = <player> submenu_index = <submenu_index>
        return
    endif
endif)qb";

constexpr std::string_view kWorList = R"qb(if GotParam struct{wor_list}
    imported_remove_from_list profile_list = <profile_list>
endif)qb";

constexpr std::string_view kWorBack = R"qb(if GotParam struct{wor_list}
    // The player's character imported: not in this list, so no focus on it (the game's search would end on
    // the last element); the state made again without focus_param (not merged with the one before).
    if StructureContains structure = $imported_character_ids <current_character_id>
        select_rocker_options = {
            options = <array>
            add_shortcuts = <add_shortcuts>
            title = qs'D1D16496'
        }
    endif
    FormatText checksumname = games_menu "imported_rocker_games%i" i = <submenu_index>
    AddParam structure_name = select_rocker_options name = back_script value = imported_rocker_back
    AddParam structure_name = select_rocker_options name = back_params value = { menu = <games_menu> player = <player> submenu_index = <submenu_index> }
endif)qb";

void PatchRockerMenu(Text& t) {
  constexpr std::string_view kRequire = "RequireParams struct{[n:player,submenu_index],all}";
  constexpr std::string_view kList = "CharacterProfileGetList savegame = <savegame>";
  constexpr std::string_view kAdd = "band_lobby_add_characters_to_menu {";
  constexpr std::string_view kState =
      "AddParam structure_name = submenu_states name = <select_rocker> value = <select_rocker_options>";
  size_t i = Need(t.Find(kRequire), kRequire);
  t.Insert(i + 1, kGamesFirst);
  i = Need(t.Find(kList), kList);
  if (!t.Is(i + 1, kAdd)) throw Missing{std::string(kAdd)};
  t.Insert(i + 1, kWorList);
  i = Need(t.Find(kState), kState);
  t.Insert(i, kWorBack);
}

// --- the songs' bands (local_docs/94 section 5; our scripts in kBandScripts) -----------------------------------------
// change_band_for_song: its end outside career (the game's band never changes there) gives the song's band.
void PatchChangeBand(Text& t) {
  constexpr std::string_view kFalse = "return struct{false}";
  std::optional<size_t> last;
  for (size_t i = 0; i < t.size(); ++i) {
    if (t.Is(i, kFalse)) last = i;
  }
  t.Insert(Need(last, kFalse),
           "// Imported characters (src/imported_characters.cpp): a song of an imported band gets its band.\n"
           "imported_band_apply");
}

// The players' own characters back once the song is over: won, failed, or left (and at the next apply).
void PatchRestore(Text& t) {
  t.Insert(1, "// Imported characters (imported_band_apply): the players' own characters back.\nimported_band_restore");
}

// persistent_band_get_correct_vocals_character: for a singer the game plays (a part no one plays, and the song says
// the singer's sex) it takes the player's own character again (character_id, not the chosen one), so a song's band
// kept the player's vocalist (local_docs/94 section 9). A member the band gave is left in place.
void PatchVocals(Text& t) {
  constexpr std::string_view kRequire = "RequireParams struct{[n:player],all}";
  const size_t i = Need(t.Find(kRequire), kRequire);
  t.Insert(i + 1,
           "// Imported characters (imported_band_apply): a song's band member stays.\n"
           "if imported_band_holds player = <player>\n"
           "    return struct{false}\n"
           "endif");
}

struct Patcher {
  std::string_view name;
  void (*patch)(Text&);
};
constexpr Patcher kPatchers[] = {
    {"cas_drum_stick_bake_transforms", PatchSticks},
    {"create_band_member", PatchBandMember},
    {"register_initial_character_profiles", PatchRegister},
    {"band_lobby_build_select_rocker_submenu", PatchRockerMenu},
    {"change_band_for_song", PatchChangeBand},
    {"persistent_band_get_correct_vocals_character", PatchVocals},
    {"GuitarEvent_SongWon", PatchRestore},
    {"GuitarEvent_SongFailed", PatchRestore},
    {"ui_destroy_gameplay", PatchRestore},
};

// "Elige un rockero" by game (local_docs/87 "The rocker menu by game"): the games (GH WoR first, its list the game's
// own), a game's characters, a character's variants. Each level a state of band_lobby_submenu_states of its own, made
// as band_lobby_build_select_rocker_submenu makes select_rocker<i>; the data is the C++'s imported_rocker_menu
// (src/imported_characters.cpp, SetRockerMenu). Written in the game's own forms.
constexpr std::string_view kOwnScripts = R"qb(
// true when the imported characters' menu has a game (our band_lobby_build_select_rocker_submenu opens it then).
script imported_rocker_menu_has_games
games = ( ( $imported_rocker_menu ) . games )
GetArraySize <games>
if ( <array_size> > 0 )
    return struct{true}
endif
return struct{false}
endscript

// The profile list without the imported characters (the GH WoR list).
script imported_remove_from_list
RequireParams struct{[n:profile_list],all}
kept = [ ]
GetArraySize <profile_list>
num = <array_size>
if ( <num> > 0 )
    i = 0
    begin
        this_id = ( <profile_list> [ <i> ] )
        if NOT StructureContains structure = $imported_character_ids <this_id>
            AddArrayElement {
                array = <kept>
                element = <this_id>
            }
            kept = <array>
        endif
        i = ( <i> + 1 )
    repeat <num>
endif
return profile_list = <kept>
endscript

// Back to a level before (each level's back_script past the first).
script imported_rocker_back
RequireParams struct{[n:menu,player,submenu_index],all}
band_lobby_change_menu action = back menu = <menu> player = <player> submenu_index = <submenu_index> no_forced
endscript

// Level 1: "GH WoR" (the game's list) and the games with imported characters.
script imported_build_rocker_games
RequireParams struct{[n:player,submenu_index],all}
FormatText checksumname = submenu_data "band_lobby_submenu_data_%i" i = <submenu_index>
submenu_states = ( $band_lobby_submenu_states )
if ( $ <submenu_data> . is_managed = 0 )
    back_menu = main
    add_shortcuts = 1
else
    back_menu = manage_member
    add_shortcuts = 0
endif
games = ( ( $imported_rocker_menu ) . games )
array = [ ]
AddArrayElement {
    array = <array>
    element = {
        text = ( ( $imported_rocker_menu ) . wor_text )
        checksum = imported_rocker_wor
        choose_script = band_lobby_build_select_rocker_submenu
        select_params = { wor_list }
    }
}
GetArraySize <games>
num_games = <array_size>
i = 0
begin
    game = ( <games> [ <i> ] )
    AddArrayElement {
        array = <array>
        element = {
            text = ( <game> . text )
            checksum = ( <game> . id )
            choose_script = imported_build_rocker_characters
            select_params = { game_index = <i> }
        }
    }
    i = ( <i> + 1 )
repeat <num_games>
FormatText checksumname = games_menu "imported_rocker_games%i" i = <submenu_index>
state = {
    options = <array>
    add_shortcuts = <add_shortcuts>
    back_script = band_lobby_cancel_select_rocker
    back_params = {
        menu = <back_menu>
        player = <player>
        submenu_index = <submenu_index>
    }
    title = qs'D1D16496'
}
AddParam structure_name = submenu_states name = <games_menu> value = <state>
Change band_lobby_submenu_states = <submenu_states>
band_lobby_change_menu action = Forward menu = <games_menu> player = <player> submenu_index = <submenu_index> no_forced
endscript

// Level 2: a game's characters (the preview shows each one's first variant).
script imported_build_rocker_characters
RequireParams struct{[n:player,submenu_index,game_index],all}
get_savegame_from_player player = <player>
submenu_states = ( $band_lobby_submenu_states )
games = ( ( $imported_rocker_menu ) . games )
game = ( <games> [ <game_index> ] )
characters = ( <game> . characters )
array = [ ]
GetArraySize <characters>
num_characters = <array_size>
i = 0
begin
    character = ( <characters> [ <i> ] )
    first = ( <character> . first )
    AddArrayElement {
        array = <array>
        element = {
            text = ( <character> . text )
            checksum = ( <character> . id )
            choose_script = imported_build_rocker_variants
            select_params = {
                game_index = <game_index>
                character_index = <i>
            }
            additional_focus_script = band_lobby_focus_rocker
            additional_focus_params = {
                player = <player>
                submenu_index = <submenu_index>
                character_id = <first>
                savegame = <savegame>
            }
            additional_unfocus_script = band_lobby_unfocus_rocker
            additional_unfocus_params = {
                player = <player>
                submenu_index = <submenu_index>
                character_id = <first>
                savegame = <savegame>
            }
        }
    }
    i = ( <i> + 1 )
repeat <num_characters>
FormatText checksumname = games_menu "imported_rocker_games%i" i = <submenu_index>
FormatText checksumname = characters_menu "imported_rocker_characters%i" i = <submenu_index>
state = {
    options = <array>
    add_shortcuts = 0
    back_script = imported_rocker_back
    back_params = {
        menu = <games_menu>
        player = <player>
        submenu_index = <submenu_index>
    }
    title = qs'D1D16496'
}
AddParam structure_name = submenu_states name = <characters_menu> value = <state>
Change band_lobby_submenu_states = <submenu_states>
band_lobby_change_menu action = Forward menu = <characters_menu> player = <player> submenu_index = <submenu_index> no_forced
endscript

// Level 3: a character's variants, each element as the game's own rocker elements are (band_lobby_select_rocker).
script imported_build_rocker_variants
RequireParams struct{[n:player,submenu_index,game_index,character_index],all}
get_savegame_from_player player = <player>
submenu_states = ( $band_lobby_submenu_states )
// The focus on the player's own character only when it is one of these (else the game's search runs past the end).
FormatText checksumname = submenu_data "band_lobby_submenu_data_%i" i = <submenu_index>
GetPlayerInfo ( $ <submenu_data> . player ) character_id out = current_character_id
found = 0
games = ( ( $imported_rocker_menu ) . games )
game = ( <games> [ <game_index> ] )
characters = ( <game> . characters )
character = ( <characters> [ <character_index> ] )
variants = ( <character> . variants )
array = [ ]
GetArraySize <variants>
num_variants = <array_size>
i = 0
begin
    variant = ( <variants> [ <i> ] )
    this_id = ( <variant> . id )
    if ( <this_id> = <current_character_id> )
        found = 1
    endif
    AddArrayElement {
        array = <array>
        element = {
            text = ( <variant> . text )
            checksum = <this_id>
            choose_script = band_lobby_select_rocker
            select_params = {
                savegame = <savegame>
                character_id = <this_id>
                character_savegame = <savegame>
                player = <player>
                submenu_index = <submenu_index>
            }
            additional_focus_script = band_lobby_focus_rocker
            additional_focus_params = {
                player = <player>
                submenu_index = <submenu_index>
                character_id = <this_id>
                savegame = <savegame>
            }
            additional_unfocus_script = band_lobby_unfocus_rocker
            additional_unfocus_params = {
                player = <player>
                submenu_index = <submenu_index>
                character_id = <this_id>
                savegame = <savegame>
            }
        }
    }
    i = ( <i> + 1 )
repeat <num_variants>
FormatText checksumname = characters_menu "imported_rocker_characters%i" i = <submenu_index>
FormatText checksumname = variants_menu "imported_rocker_variants%i" i = <submenu_index>
state = {
    options = <array>
    add_shortcuts = 0
    back_script = imported_rocker_back
    back_params = {
        menu = <characters_menu>
        player = <player>
        submenu_index = <submenu_index>
    }
    title = qs'D1D16496'
}
if ( <found> = 1 )
    AddParam structure_name = state name = focus_param value = character_id
endif
AddParam structure_name = submenu_states name = <variants_menu> value = <state>
Change band_lobby_submenu_states = <submenu_states>
band_lobby_change_menu action = Forward menu = <variants_menu> player = <player> submenu_index = <submenu_index> no_forced
endscript
)qb";


// The songs' bands (local_docs/94 section 5; the data from src/imported_characters.cpp's SetSongBands). Written in the
// game's own forms; the players' characters are set as the band lobby sets them (set_chosen_character_id), not stored.
constexpr std::string_view kBandScripts = R"qb(
// Called at change_band_for_song's end outside career. In Quickplay+ off the network, a song of $imported_song_bands
// (its title and artist) gets its band: each part's player the member of that part ($imported_auto_assign: bots, the
// parts no one plays; all, every part); a guitarist with the song's guitar is a profile of its own (the C++'s variant).
script imported_band_apply
imported_band_restore
if ( $imported_auto_assign = off )
    return
endif
if ( $is_network_game = 1 )
    return
endif
gamemode_gettype
if NOT ( <type> = quickplay )
    return
endif
Playlist_GetCurrentSong
if ( <current_song> = null OR <current_song> = none )
    return
endif
if NOT FastStructureContains structure = $gh_songlist_props name = <current_song>
    return
endif
song_struct = ( $gh_songlist_props . <current_song> )
if NOT StructureContains structure = <song_struct> title
    return
endif
if NOT StructureContains structure = <song_struct> artist
    return
endif
songs = ( $imported_song_bands )
GetArraySize <songs>
num_songs = <array_size>
if ( <num_songs> = 0 )
    return
endif
found = 0
i = 0
begin
    band = ( <songs> [ <i> ] )
    if ( ( <song_struct> . title ) = ( <band> . title ) )
        if ( ( <song_struct> . artist ) = ( <band> . artist ) )
            found = 1
            break
        endif
    endif
    i = ( <i> + 1 )
repeat <num_songs>
if ( <found> = 0 )
    return
endif
saved = { }
given = { }
get_player_infos_in_use
i = 0
begin
    player = ( <player_infos_in_use> [ <i> ] )
    GetPlayerInfo <player> part
    member = none
    if ( <part> = guitar )
        member = ( <band> . guitarist )
    elseif ( <part> = bass )
        member = ( <band> . bassist )
    elseif ( <part> = drum )
        member = ( <band> . drummer )
    elseif ( <part> = vocals )
        member = ( <band> . vocalist )
    endif
    if ( $imported_auto_assign = bots )
        if PlayerInfoEquals <player> in_game = 1
            member = none
        endif
    endif
    if NOT ( <member> = none )
        if StructureContains structure = <given> <member>
            member = none
        endif
    endif
    if NOT ( <member> = none )
        GetPlayerInfo <player> chosen_character_id
        GetPlayerInfo <player> chosen_character_savegame
        FormatText checksumname = key "player%i" i = <player>
        AddParam structure_name = saved name = <key> value = { id = <chosen_character_id> savegame = <chosen_character_savegame> member = <member> }
        AddParam structure_name = given name = <member> value = 1
        GetPlayerInfo <player> character_savegame
        savegame = <character_savegame>
        if ( <savegame> < 0 )
            get_persistent_band_savegame
        endif
        set_chosen_character_id player = <player> id = <member> savegame = <savegame> no_store
    endif
    i = ( <i> + 1 )
repeat 4
Change imported_band_saved = <saved>
endscript

// The players' own characters back (unless a player chose another meanwhile).
script imported_band_restore
saved = ( $imported_band_saved )
GetMaxPlayers
player = 1
begin
    FormatText checksumname = key "player%i" i = <player>
    if StructureContains structure = <saved> <key>
        entry = ( <saved> . <key> )
        GetPlayerInfo <player> chosen_character_id
        if ( <chosen_character_id> = ( <entry> . member ) )
            set_chosen_character_id player = <player> id = ( <entry> . id ) savegame = ( <entry> . savegame ) no_store
        endif
    endif
    player = ( <player> + 1 )
repeat <max_players>
Change imported_band_saved = { }
endscript

// true while the player plays the member imported_band_apply gave it (persistent_band_get_correct_vocals_character
// leaves it then).
script imported_band_holds
RequireParams struct{[n:player],all}
saved = ( $imported_band_saved )
FormatText checksumname = key "player%i" i = <player>
if StructureContains structure = <saved> <key>
    GetPlayerInfo <player> chosen_character_id
    if ( <chosen_character_id> = ( ( <saved> . <key> ) . member ) )
        return struct{true}
    endif
endif
return struct{false}
endscript

)qb";

}  // namespace

std::vector<std::string_view> PatchedScripts() {
  std::vector<std::string_view> names;
  for (const Patcher& p : kPatchers) names.push_back(p.name);
  return names;
}

bool Patch(std::string_view name, std::span<const uint8_t> body, qb::Script& out, std::string* error) {
  const Patcher* patcher = nullptr;
  for (const Patcher& p : kPatchers) {
    if (p.name == name) patcher = &p;
  }
  if (!patcher) {
    if (error) *error = "not a script we change";
    return false;
  }
  std::string source, e;
  std::vector<uint8_t> again;
  if (!qb::Source(body, source, &e) || !qb::Compile(source, again, &e)) {
    if (error) *error = "its bytecode not read: " + e;
    return false;
  }
  if (!std::equal(again.begin(), again.end(), body.begin(), body.end())) {
    if (error) *error = "its bytecode not read back as it is";
    return false;
  }
  Text text(source);
  try {
    patcher->patch(text);
  } catch (const Missing& m) {
    if (error) *error = "a line not found: " + m.line;
    return false;
  }
  const std::string joined = text.Joined();
  out = {};
  if (!qb::Compile(joined, out.body, &e)) {
    if (error) *error = "not compiled with our lines: " + e;
    return false;
  }
  out.name = std::string(name);
  out.key = qb::Key(name);
  out.checksum = qb::Crc(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(joined.data()), joined.size()));
  return true;
}

bool CompileOwn(std::vector<qb::Script>& out, std::string* error) {
  return qb::CompileFile(kOwnScripts, out, error) && qb::CompileFile(kBandScripts, out, error);
}

}  // namespace imported_scripts
