#pragma once

// ---------------------------------------------------------------------------
// Key sets: the player picks the Original keys, the New keys, or a custom set
// saved by name. A set holds a combo for every rebindable key (the config
// section "Keybinds", plus DumpProbe, which is registered but has no config
// row). Blocking flags are not part of a set.
//
// The active set is never stored. ActiveName compares the saved keys with every
// set, so it stays right when a key is changed by hand in the config.
//
// Threads:
//   - RequestApply may be called from any thread, including a draw callback:
//     it only records the request.
//   - ApplyPending runs on the game thread at the top of the engine tick. It
//     validates the set, writes the keys that differ to the config and
//     re-registers the keybinds (Input::Rebind). The result is in LastStatus.
//   - ActiveName, ListNames, IsBuiltIn, LastStatus, CustomAvailable and
//     SuggestName only read memory (ActiveName re-reads the saved keys at most
//     once a second), so a draw callback may call them every frame.
//   - SaveCurrent, Rename and Delete rewrite the key sets file. Call them from
//     a button handler, never per frame. Each returns true on success and sets
//     LastStatus either way.
//
// Nothing is written at startup or on load.
// ---------------------------------------------------------------------------

#include "plugin_interface.h"

#include <string>
#include <vector>

namespace CameraControls::KeySets
{
	// What ActiveName returns when the saved keys match no set.
	inline constexpr const char* kCustomUnsaved = "Custom (unsaved)";

	struct Status
	{
		std::string text;             // one line for the player; empty before the first change
		bool        ok      = true;   // false: the last action failed, text says why
		unsigned    counter = 0;      // moves on every status or set change
	};

	// Reads the saved sets from `path` (the plugin's config folder,
	// "CameraControls-Presets.ini"). A missing file is fine. A file that cannot
	// be read leaves the built-in sets working and CustomAvailable() false.
	// Shutdown then Init leaves no state behind (hot reload).
	void Init(const std::string& path);
	void Shutdown();

	// False when the saved file could not be read; saving, renaming and
	// deleting are refused then.
	bool CustomAvailable();

	// Original, New, then the saved sets in file order.
	std::vector<std::string> ListNames();
	bool IsBuiltIn(const std::string& name);

	// The set the saved keys match, or kCustomUnsaved.
	std::string ActiveName();

	void RequestApply(const std::string& name);
	void ApplyPending(IPluginSelf* self);

	Status LastStatus();

	// Saves the keys as they are now under `name` (an existing saved set of the
	// same name is replaced; a built-in name is refused).
	bool SaveCurrent(const std::string& name);
	bool Rename(const std::string& from, const std::string& to);
	bool Delete(const std::string& name);

	// A free name for a new set: "My keys", then "My keys 2", "My keys 3"...
	std::string SuggestName();
}
