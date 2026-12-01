#include "key_sets_core.h"
#include "bind_shape.h"

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <utility>

namespace CameraControls::KeySets::Core
{
	namespace
	{
		namespace fs = std::filesystem;

		using Input::NamesEqual;
		using Input::ParseBindName;
		using Input::SameBind;

		NamedSet MakeBuiltIn(const char* name, bool newer)
		{
			NamedSet set;
			set.name = name;
			for (const KeyDef& def : kKeys)
				set.combos.emplace_back(newer ? def.newer : def.original);
			return set;
		}

		std::string Trim(const std::string& text)
		{
			size_t first = 0;
			size_t last  = text.size();
			while (first < last && (text[first] == ' ' || text[first] == '\t'))
				++first;
			while (last > first && (text[last - 1] == ' ' || text[last - 1] == '\t'))
				--last;
			return text.substr(first, last - first);
		}

		bool HasControlChar(const std::string& text)
		{
			for (const char c : text)
				if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f)
					return true;
			return false;
		}

		const NamedSet* FindIn(const std::vector<NamedSet>& sets, const std::string& name)
		{
			for (const NamedSet& set : sets)
				if (NamesEqual(set.name, name))
					return &set;
			return nullptr;
		}
	}

	int FindKey(const std::string& key)
	{
		for (int i = 0; i < kKeyCount; ++i)
			if (key == kKeys[i].key)
				return i;
		return -1;
	}

	const NamedSet& BuiltIn(int index)
	{
		static const NamedSet sets[kBuiltInCount] = {
			MakeBuiltIn(kOriginalName, false),
			MakeBuiltIn(kNewName, true),
		};
		return sets[index];
	}

	bool IsBuiltInName(const std::string& name)
	{
		for (int i = 0; i < kBuiltInCount; ++i)
			if (NamesEqual(name, BuiltIn(i).name))
				return true;
		return false;
	}

	std::string CheckName(const std::string& name)
	{
		if (name.empty())
			return "Enter a name.";
		if (name.size() > kMaxNameLen)
			return "A name can be at most 40 characters.";
		if (HasControlChar(name))
			return "A name cannot contain control characters.";
		if (name.find_first_of("[]=:") != std::string::npos)
			return "A name cannot contain [ ] = or :.";
		if (name.front() == ' ' || name.back() == ' ')
			return "A name cannot start or end with a space.";
		if (IsBuiltInName(name))
			return "\"" + name + "\" is a built-in set.";
		return {};
	}

	bool SameCombos(const Combos& a, const Combos& b)
	{
		if (a.size() != b.size())
			return false;
		for (size_t i = 0; i < a.size(); ++i)
			if (!SameBind(a[i], b[i]))
				return false;
		return true;
	}

	bool Validate(const Combos& combos, std::string& error)
	{
		if (combos.size() != static_cast<size_t>(kKeyCount))
		{
			error = "The set does not list every key.";
			return false;
		}

		for (int i = 0; i < kKeyCount; ++i)
		{
			if (combos[i].empty())
			{
				error = std::string("The set has no key for ") + kKeys[i].key + ".";
				return false;
			}

			const Input::BindShape shape = ParseBindName(combos[i]);
			if (shape.baseKey.empty())
			{
				error = std::string("\"") + combos[i] + "\" for " + kKeys[i].key + " is not a key.";
				return false;
			}

			// Escape closes things in the game, so only the key that leaves
			// playback may sit on it.
			if (shape.mods == 0 && NamesEqual(shape.baseKey, "Escape") &&
			    std::string(kKeys[i].key) != "ExitPlayback")
			{
				error = std::string(kKeys[i].key) + " cannot be on Escape by itself.";
				return false;
			}
		}

		for (int i = 0; i < kKeyCount; ++i)
		{
			for (int j = i + 1; j < kKeyCount; ++j)
			{
				if (SameBind(combos[i], combos[j]))
				{
					error = std::string(kKeys[i].key) + " and " + kKeys[j].key +
					        " are both on " + combos[i] + ".";
					return false;
				}
			}
		}

		return true;
	}

	// -----------------------------------------------------------------------
	// Store
	// -----------------------------------------------------------------------

	void Store::Clear()
	{
		m_path.clear();
		m_sets.clear();
		m_locked = false;
		m_problem.clear();
	}

	const NamedSet* Store::Find(const std::string& name) const
	{
		return FindIn(m_sets, name);
	}

	bool Store::Load(const std::string& path)
	{
		Clear();
		m_path = path;

		FILE* file = nullptr;
		const errno_t err = fopen_s(&file, path.c_str(), "rb");
		if (err == ENOENT)
			return true;

		auto lock = [this](const std::string& why)
		{
			m_sets.clear();
			m_locked  = true;
			m_problem = why;
			return false;
		};

		if (err != 0 || !file)
			return lock("the key sets file could not be opened");

		std::string text;
		char        chunk[4096];
		size_t      got = 0;
		while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0)
			text.append(chunk, got);
		const bool readFailed = ferror(file) != 0;
		fclose(file);

		if (readFailed)
			return lock("the key sets file could not be read in full");

		if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
			text.erase(0, 3);

		int    current = -1;
		size_t pos     = 0;
		while (pos <= text.size())
		{
			const size_t eol = text.find('\n', pos);
			const size_t end = (eol == std::string::npos) ? text.size() : eol;
			std::string  line = Trim(text.substr(pos, end - pos));
			pos = end + 1;

			if (!line.empty() && line.back() == '\r')
				line = Trim(line.substr(0, line.size() - 1));
			if (line.empty() || line[0] == ';' || line[0] == '#')
				continue;

			if (line[0] == '[')
			{
				if (line.back() != ']')
					return lock("a section header has no closing bracket");

				const std::string header = line.substr(1, line.size() - 2);
				const size_t      colon  = header.find(':');
				if (colon == std::string::npos || header.substr(0, colon) != kGroup)
					return lock("the file holds a section that is not a key set");

				NamedSet set;
				set.name = header.substr(colon + 1);
				set.combos.assign(kKeyCount, std::string());

				if (!CheckName(set.name).empty() || FindIn(m_sets, set.name))
					return lock("a key set has a name that cannot be used or appears twice");

				m_sets.push_back(std::move(set));
				current = static_cast<int>(m_sets.size()) - 1;
				continue;
			}

			const size_t equals = line.find('=');
			if (current < 0 || equals == std::string::npos)
				return lock("a line is not a key set entry");

			const int index = FindKey(Trim(line.substr(0, equals)));
			if (index < 0 || !m_sets[current].combos[index].empty())
				return lock("a key set has an unknown or repeated key");

			m_sets[current].combos[index] = Trim(line.substr(equals + 1));
		}

		return true;
	}

	bool Store::Write(const std::vector<NamedSet>& sets, std::string& error) const
	{
		if (m_path.empty())
		{
			error = "There is no key sets file to save to.";
			return false;
		}

		std::string text =
			"; CameraControls key sets. One [KeySets:<name>] section per set, one\n"
			"; <key>=<combo> line per key. Written by the plugin; edit with care.\n";
		for (const NamedSet& set : sets)
		{
			text += "\n[" + std::string(kGroup) + ":" + set.name + "]\n";
			for (int i = 0; i < kKeyCount; ++i)
				text += std::string(kKeys[i].key) + "=" + set.combos[i] + "\n";
		}

		// Written next to the file and renamed over it, so a failed write leaves
		// the old file whole.
		const fs::path path(m_path);
		const fs::path tmp = m_path + ".tmp";
		std::error_code ec;

		fs::create_directories(path.parent_path(), ec);

		FILE* file = nullptr;
		if (fopen_s(&file, tmp.string().c_str(), "wb") != 0 || !file)
		{
			error = "Could not write the key sets file.";
			return false;
		}

		const bool wrote = fwrite(text.data(), 1, text.size(), file) == text.size();
		const bool closed = fclose(file) == 0;
		if (!wrote || !closed)
		{
			fs::remove(tmp, ec);
			error = "Could not write the key sets file.";
			return false;
		}

		fs::rename(tmp, path, ec);
		if (ec)
		{
			fs::remove(tmp, ec);
			error = "Could not replace the key sets file. Is it read-only?";
			return false;
		}

		return true;
	}

	namespace
	{
		const char* const kLockedMessage =
			"The key sets file could not be read, so custom sets are unavailable.";
	}

	bool Store::Save(const std::string& name, const Combos& combos, std::string& error)
	{
		if (m_locked)
		{
			error = kLockedMessage;
			return false;
		}

		error = CheckName(name);
		if (!error.empty())
			return false;

		if (combos.size() != static_cast<size_t>(kKeyCount))
		{
			error = "The set does not list every key.";
			return false;
		}
		for (const std::string& combo : combos)
		{
			if (combo.empty() || HasControlChar(combo))
			{
				error = "Every key needs a combo without control characters.";
				return false;
			}
		}

		std::vector<NamedSet> updated = m_sets;
		bool replaced = false;
		for (NamedSet& set : updated)
		{
			if (NamesEqual(set.name, name))
			{
				set.name   = name;
				set.combos = combos;
				replaced   = true;
				break;
			}
		}
		if (!replaced)
			updated.push_back(NamedSet{ name, combos });

		if (!Write(updated, error))
			return false;

		m_sets = std::move(updated);
		return true;
	}

	bool Store::Rename(const std::string& from, const std::string& to, std::string& error)
	{
		if (m_locked)
		{
			error = kLockedMessage;
			return false;
		}

		if (!Find(from))
		{
			error = "There is no saved set called \"" + from + "\".";
			return false;
		}

		error = CheckName(to);
		if (!error.empty())
			return false;

		const NamedSet* clash = Find(to);
		if (clash && !NamesEqual(from, to))
		{
			error = "\"" + to + "\" is already used.";
			return false;
		}

		std::vector<NamedSet> updated = m_sets;
		for (NamedSet& set : updated)
		{
			if (NamesEqual(set.name, from))
			{
				set.name = to;
				break;
			}
		}

		if (!Write(updated, error))
			return false;

		m_sets = std::move(updated);
		return true;
	}

	bool Store::Delete(const std::string& name, std::string& error)
	{
		if (m_locked)
		{
			error = kLockedMessage;
			return false;
		}

		if (!Find(name))
		{
			error = "There is no saved set called \"" + name + "\".";
			return false;
		}

		std::vector<NamedSet> updated;
		for (const NamedSet& set : m_sets)
			if (!NamesEqual(set.name, name))
				updated.push_back(set);

		if (!Write(updated, error))
			return false;

		m_sets = std::move(updated);
		return true;
	}

	std::string Store::Suggest(const std::string& base) const
	{
		std::string stem = base.size() > kMaxNameLen - 4 ? base.substr(0, kMaxNameLen - 4) : base;

		// A built-in name is fine as a base: "Original 2" is a valid name.
		if (!CheckName(stem).empty() && !IsBuiltInName(stem))
			stem = "My keys";

		if (!Find(stem) && CheckName(stem).empty())
			return stem;

		for (int n = 2;; ++n)
		{
			const std::string candidate = stem + " " + std::to_string(n);
			if (CheckName(candidate).empty() && !Find(candidate))
				return candidate;
		}
	}

	std::string MatchName(const Store& store, const Combos& live)
	{
		for (int i = 0; i < kBuiltInCount; ++i)
			if (SameCombos(BuiltIn(i).combos, live))
				return BuiltIn(i).name;

		for (size_t i = 0; i < store.Count(); ++i)
			if (SameCombos(store.At(i).combos, live))
				return store.At(i).name;

		return {};
	}

	// -----------------------------------------------------------------------
	// PendingRequest
	// -----------------------------------------------------------------------

	void PendingRequest::Post(const std::string& name)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_name = name;
		m_flag.store(true, std::memory_order_release);
	}

	bool PendingRequest::Take(std::string& name)
	{
		if (!m_flag.load(std::memory_order_acquire))
			return false;

		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_flag.exchange(false, std::memory_order_acq_rel))
			return false;

		name = std::move(m_name);
		m_name.clear();
		return true;
	}
}
