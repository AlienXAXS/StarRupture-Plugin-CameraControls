#include "key_sets.h"
#include "bind_shape.h"
#include "input_binds.h"
#include "key_sets_core.h"
#include "plugin_config.h"
#include "plugin_helpers.h"

#include <chrono>
#include <mutex>

namespace CameraControls::KeySets
{
	namespace
	{
		using namespace Core;

		// Re-reading the saved keys costs a config read per key, so the derived
		// name is reused for this long unless a set or status change comes first.
		constexpr std::chrono::milliseconds kActiveCacheAge{ 1000 };

		std::mutex     g_mutex;            // guards everything below except g_pending
		Store          g_store;
		Status         g_status;
		std::string    g_activeName;
		unsigned       g_activeCounter = 0;
		bool           g_activeValid   = false;
		std::chrono::steady_clock::time_point g_activeAt;

		PendingRequest g_pending;

		// Caller holds g_mutex.
		void SetStatus(const std::string& text, bool ok)
		{
			g_status.text = text;
			g_status.ok   = ok;
			++g_status.counter;
		}

		bool Fail(const std::string& text)
		{
			SetStatus(text, false);
			return false;
		}

		// The saved keys as they are right now, one combo per key in the table.
		Combos ReadLive()
		{
			Combos live;
			live.reserve(kKeyCount);
			for (const KeyDef& def : kKeys)
			{
				char buffer[64] = {};
				live.emplace_back(CameraControlsConfig::Config::GetKeybind(
					def.key, def.original, buffer, sizeof(buffer)));
			}
			return live;
		}

		// Caller holds g_mutex. Built-in sets first, so they win a name clash in
		// a hand-edited file (which the store would not have accepted anyway).
		const NamedSet* FindSet(const std::string& name)
		{
			for (int i = 0; i < kBuiltInCount; ++i)
				if (Input::NamesEqual(name, BuiltIn(i).name))
					return &BuiltIn(i);
			return g_store.Find(name);
		}
	}

	void Init(const std::string& path)
	{
		Shutdown();

		std::lock_guard<std::mutex> lock(g_mutex);
		if (!g_store.Load(path))
		{
			LOG_WARN("KeySets: %s -- only the built-in key sets are available", g_store.Problem().c_str());
		}
	}

	void Shutdown()
	{
		std::string discarded;
		while (g_pending.Take(discarded)) {}

		std::lock_guard<std::mutex> lock(g_mutex);
		g_store.Clear();
		g_status        = Status{};
		g_activeName.clear();
		g_activeValid   = false;
		g_activeCounter = 0;
	}

	bool CustomAvailable()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return !g_store.Locked();
	}

	std::vector<std::string> ListNames()
	{
		std::vector<std::string> names;
		for (int i = 0; i < kBuiltInCount; ++i)
			names.push_back(BuiltIn(i).name);

		std::lock_guard<std::mutex> lock(g_mutex);
		for (size_t i = 0; i < g_store.Count(); ++i)
			names.push_back(g_store.At(i).name);
		return names;
	}

	bool IsBuiltIn(const std::string& name)
	{
		return IsBuiltInName(name);
	}

	std::string ActiveName()
	{
		const auto now = std::chrono::steady_clock::now();

		unsigned counterBefore = 0;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			if (g_activeValid && g_activeCounter == g_status.counter &&
			    now - g_activeAt < kActiveCacheAge)
			{
				return g_activeName;
			}
			counterBefore = g_status.counter;
		}

		// Read outside the lock; the config read is the slow part.
		const Combos live = ReadLive();

		std::lock_guard<std::mutex> lock(g_mutex);
		const std::string match = MatchName(g_store, live);
		const std::string name  = match.empty() ? kCustomUnsaved : match;

		// An apply, save, rename or delete that ran during the read leaves
		// the cache invalid so the next call reads the keys again.
		if (counterBefore == g_status.counter)
		{
			g_activeName    = name;
			g_activeCounter = counterBefore;
			g_activeAt      = now;
			g_activeValid   = true;
		}
		return name;
	}

	void RequestApply(const std::string& name)
	{
		g_pending.Post(name);
	}

	void ApplyPending(IPluginSelf* self)
	{
		// The server build has no input hooks, so there is nothing to re-bind.
		if (!self || !self->config || !self->hooks || !self->hooks->Input)
			return;

		std::string name;
		if (!g_pending.Take(name))
			return;

		std::string setName;
		Combos      target;
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			const NamedSet* set = FindSet(name);
			if (!set)
			{
				Fail("There is no key set called \"" + name + "\".");
				return;
			}
			setName = set->name;
			target  = set->combos;
		}

		std::string error;
		if (!Validate(target, error))
		{
			std::lock_guard<std::mutex> lock(g_mutex);
			Fail("Key set \"" + setName + "\" was not applied: " + error);
			return;
		}

		// Only the keys that differ, so a set that is already in place writes
		// nothing and leaves the keybinds alone.
		const Combos live = ReadLive();
		int  written = 0;
		std::string failedKey;
		for (int i = 0; i < kKeyCount; ++i)
		{
			if (Input::SameBind(live[i], target[i]))
				continue;

			if (!self->config->WriteString(self, "Keybinds", kKeys[i].key, target[i].c_str()))
			{
				failedKey = kKeys[i].key;
				break;
			}
			++written;
		}

		// Even after a failed write: the keys already written must take effect,
		// or the keybinds and the saved config would disagree.
		if (written > 0)
			Input::Rebind(self);

		std::lock_guard<std::mutex> lock(g_mutex);
		if (!failedKey.empty())
			Fail("Key set \"" + setName + "\" was only partly applied: could not save " + failedKey + ".");
		else if (written == 0)
			SetStatus("Key set \"" + setName + "\" is already in use.", true);
		else
			SetStatus("Key set \"" + setName + "\" applied.", true);
	}

	Status LastStatus()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_status;
	}

	bool SaveCurrent(const std::string& name)
	{
		const Combos live = ReadLive();

		std::lock_guard<std::mutex> lock(g_mutex);
		std::string error;
		if (!g_store.Save(name, live, error))
			return Fail(error);

		SetStatus("Saved key set \"" + name + "\".", true);
		return true;
	}

	bool Rename(const std::string& from, const std::string& to)
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		if (IsBuiltInName(from))
			return Fail("The built-in key sets cannot be renamed.");

		std::string error;
		if (!g_store.Rename(from, to, error))
			return Fail(error);

		SetStatus("Renamed key set \"" + from + "\" to \"" + to + "\".", true);
		return true;
	}

	bool Delete(const std::string& name)
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		if (IsBuiltInName(name))
			return Fail("The built-in key sets cannot be deleted.");

		std::string error;
		if (!g_store.Delete(name, error))
			return Fail(error);

		SetStatus("Deleted key set \"" + name + "\".", true);
		return true;
	}

	std::string SuggestName()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_store.Suggest("My keys");
	}
}
