#pragma once

// Bind-name parsing shared by the key registration and the key sets: the
// same separator, tokens and case-insensitivity the loader uses.

#include <cstring>
#include <string>

namespace CameraControls::Input
{
	constexpr unsigned kModShift = 1u << 0;
	constexpr unsigned kModCtrl  = 1u << 1;
	constexpr unsigned kModAlt   = 1u << 2;

	struct BindShape
	{
		std::string baseKey;    // the bind name with modifier tokens stripped
		unsigned    mods = 0;
	};

	inline bool NamesEqual(const std::string& a, const std::string& b)
	{
		return a.size() == b.size() &&
		       _stricmp(a.c_str(), b.c_str()) == 0;
	}

	// Splits "Shift+K" into { "K", kModShift }. Mirrors the loader's own
	// `ParseComboString` -- same separator, same tokens, same case-insensitivity
	// -- because the two have to agree about what a name means or the
	// suppression will not line up with the dispatch it is compensating for.
	inline BindShape ParseBindName(const std::string& name)
	{
		BindShape shape;

		size_t start = 0;
		while (start <= name.size())
		{
			const size_t plus  = name.find('+', start);
			const size_t end   = (plus == std::string::npos) ? name.size() : plus;
			const std::string token = name.substr(start, end - start);

			if (NamesEqual(token, "ctrl") || NamesEqual(token, "control"))
				shape.mods |= kModCtrl;
			else if (NamesEqual(token, "shift"))
				shape.mods |= kModShift;
			else if (NamesEqual(token, "alt"))
				shape.mods |= kModAlt;
			else if (!token.empty())
				shape.baseKey = token;

			if (plus == std::string::npos)
				break;
			start = plus + 1;
		}

		return shape;
	}


	// Two bind names that mean the same key press: same base key and the same
	// modifiers, whatever the order and case ("Shift+Ctrl+F7" == "Ctrl+Shift+F7").
	inline bool SameBind(const std::string& a, const std::string& b)
	{
		const BindShape sa = ParseBindName(a);
		const BindShape sb = ParseBindName(b);
		return sa.mods == sb.mods && NamesEqual(sa.baseKey, sb.baseKey);
	}
}
