#pragma once

// ---------------------------------------------------------------------------
// Key sets, the part with no game or loader headers: the key table, the two
// built-in sets, the name and validation rules, the saved-sets store and the
// pending-apply request. Everything here is plain C++ so the unit tests build
// it on its own. key_sets.h is the plugin-facing layer on top.
//
// The store's file layout and its write-to-temp-then-rename rewrite follow
// the SDK's PluginPresets (include/plugin_presets.h), which holds floats; this
// one holds the key combos as strings.
// ---------------------------------------------------------------------------

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace CameraControls::KeySets::Core
{
	// One row per rebindable key: the config key (section "Keybinds"), and what
	// the Original and New built-in sets bind it to. DumpProbe is the one key
	// with no config schema row; it is still a registered key, so it is part of
	// every set.
	struct KeyDef
	{
		const char* key;
		const char* original;
		const char* newer;
	};

	inline constexpr KeyDef kKeys[] = {
		{ "ToggleEditor",    "F7",          "Ctrl+Shift+F7"   },
		{ "TogglePlayback",  "F8",          "F5"              },
		{ "ToggleUI",        "F9",          "H"               },
		{ "ExitPlayback",    "Escape",      "Escape"          },
		{ "DumpProbe",       "Home",        "Ctrl+Shift+Home" },
		{ "FlyForward",      "W",           "W"               },
		{ "FlyBack",         "S",           "S"               },
		{ "FlyLeft",         "A",           "A"               },
		{ "FlyRight",        "D",           "D"               },
		{ "FlyDown",         "Q",           "Q"               },
		{ "FlyUp",           "E",           "E"               },
		{ "FlyBoost",        "LeftShift",   "LeftShift"       },
		{ "FlyCrawl",        "LeftControl", "LeftControl"     },
		{ "RollLeft",        "Z",           "Z"               },
		{ "RollRight",       "C",           "C"               },
		{ "FovIn",           "R",           "R"               },
		{ "FovOut",          "F",           "F"               },
		{ "ResetRotation",   "X",           "X"               },
		{ "CaptureKeyframe", "K",           "K"               },
		{ "InsertKeyframe",  "I",           "Insert"          },
		{ "UpdateKeyframe",  "U",           "U"               },
		{ "GotoKeyframe",    "G",           "G"               },
		{ "DeleteKeyframe",  "Delete",      "Delete"          },
		{ "PrevKeyframe",    "Comma",       "Comma"           },
		{ "NextKeyframe",    "Period",      "Period"          },
		{ "PlayPause",       "SpaceBar",    "SpaceBar"        },
	};

	inline constexpr int kKeyCount = static_cast<int>(sizeof(kKeys) / sizeof(kKeys[0]));

	inline constexpr size_t kMaxNameLen = 40;
	inline constexpr const char* kOriginalName = "Original";
	inline constexpr const char* kNewName      = "New";
	inline constexpr const char* kGroup        = "KeySets";

	// A set's combos, one per kKeys row in the same order. An empty string means
	// the set has no combo for that key (only a hand-edited file can do that).
	using Combos = std::vector<std::string>;

	struct NamedSet
	{
		std::string name;
		Combos      combos;
	};

	// Index of a config key in kKeys, or -1.
	int FindKey(const std::string& key);

	// The built-in sets, Original first.
	inline constexpr int kBuiltInCount = 2;
	const NamedSet& BuiltIn(int index);
	bool IsBuiltInName(const std::string& name);

	// Empty when `name` can be used for a custom set (right shape, not a
	// built-in name); otherwise a short reason. Uniqueness is the store's check.
	std::string CheckName(const std::string& name);

	// True when two sets bind every key to the same press, ignoring modifier
	// order and case ("Shift+Ctrl+F7" == "Ctrl+Shift+F7").
	bool SameCombos(const Combos& a, const Combos& b);

	// A set can be applied when every key has a combo, no two keys share one and
	// no key other than ExitPlayback is on a bare Escape. On failure `error`
	// says why.
	bool Validate(const Combos& combos, std::string& error);

	// The saved sets, in file order. Not thread-safe; the caller serialises.
	class Store
	{
	public:
		// Reads the whole file once. A missing file is an empty store. A file
		// that exists but cannot be read in full or holds anything this code
		// does not write (another group, an unknown key, a repeated section) is
		// left untouched and the store goes locked: it lists nothing and every
		// change is refused. Returns false only in that locked case.
		bool Load(const std::string& path);

		bool Locked() const { return m_locked; }
		const std::string& Problem() const { return m_problem; }

		size_t Count() const { return m_sets.size(); }
		const NamedSet& At(size_t index) const { return m_sets[index]; }
		const NamedSet* Find(const std::string& name) const;   // case-insensitive

		// Each change rewrites the file (temp file, then rename). On failure the
		// in-memory sets stay as they were and `error` says why.
		bool Save(const std::string& name, const Combos& combos, std::string& error);
		bool Rename(const std::string& from, const std::string& to, std::string& error);
		bool Delete(const std::string& name, std::string& error);

		// `base`, or "<base> 2", "<base> 3"... -- the first that is a valid,
		// unused name.
		std::string Suggest(const std::string& base) const;

		void Clear();

	private:
		bool Write(const std::vector<NamedSet>& sets, std::string& error) const;

		std::string           m_path;
		std::vector<NamedSet> m_sets;
		bool                  m_locked = false;
		std::string           m_problem;
	};

	// Name of the first built-in or stored set that binds exactly `live`, or an
	// empty string when none does.
	std::string MatchName(const Store& store, const Combos& live);

	// A request to apply a set, posted from any thread and taken on the game
	// thread. A second request before the first is taken replaces it.
	class PendingRequest
	{
	public:
		void Post(const std::string& name);
		bool Take(std::string& name);

	private:
		std::atomic<bool> m_flag{ false };
		std::mutex        m_mutex;
		std::string       m_name;
	};
}
