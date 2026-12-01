#pragma once

// ---------------------------------------------------------------------------
// The key set section of the inspector: pick Original, New or a saved set,
// apply it, and save, rename or delete the player's own sets.
//
// RENDER THREAD. Calls only the in-memory part of key_sets.h each frame; the
// functions that write the sets file run from a button click and nowhere else.
// ---------------------------------------------------------------------------

#include "plugin_interface.h"

namespace CameraControls::UI::KeySetsPanel
{
	// Draws the section's heading and contents into the current window.
	void Render(IModLoaderImGui* ui);
}
