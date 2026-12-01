#include "ui_key_sets.h"
#include "key_sets.h"
#include "key_sets_core.h"
#include "ui_theme.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace CameraControls::UI::KeySetsPanel
{
	using namespace CameraControls::Theme;

	namespace
	{
		// The combo's selection lives here, not in the key sets code: picking a
		// set in the list changes nothing until Apply is pressed.
		std::string g_selected;
		bool        g_started = false;

		// ImGui wants a raw buffer for the name box.
		char g_nameBuf[KeySets::Core::kMaxNameLen + 1] = {};

		// True once the player has typed in the name box. Rename stays off
		// until then, so it never runs on the suggested name.
		bool g_nameEdited = false;

		// The status line, re-read only when its counter moves.
		unsigned    g_statusCounter = 0;
		bool        g_statusSeen    = false;
		std::string g_statusText;
		bool        g_statusOk      = true;

		bool Contains(const std::vector<std::string>& names, const std::string& name)
		{
			return std::find(names.begin(), names.end(), name) != names.end();
		}

		void SetName(const std::string& name)
		{
			strncpy_s(g_nameBuf, sizeof(g_nameBuf), name.c_str(), _TRUNCATE);
		}

		void RefreshStatus()
		{
			const KeySets::Status status = KeySets::LastStatus();
			if (g_statusSeen && status.counter == g_statusCounter)
				return;

			g_statusSeen    = true;
			g_statusCounter = status.counter;
			g_statusText    = status.text;
			g_statusOk      = status.ok;
		}
	}

	void Render(IModLoaderImGui* ui)
	{
		ui->SeparatorText("Key sets");

		const std::vector<std::string> names  = KeySets::ListNames();
		const std::string              active = KeySets::ActiveName();

		if (!g_started)
		{
			g_started  = true;
			g_selected = Contains(names, active) ? active : (names.empty() ? std::string() : names.front());
			SetName(KeySets::SuggestName());
		}
		else if (!Contains(names, g_selected))
		{
			// Deleted or renamed away from here.
			g_selected   = names.empty() ? std::string() : names.front();
			g_nameEdited = false;
		}

		ui->AlignTextToFramePadding();
		ui->Text(("Key set: " + active).c_str());

		FullWidthItem(ui);
		if (ui->BeginCombo("##keyset", g_selected.c_str()))
		{
			for (const std::string& name : names)
			{
				if (ui->Selectable(name.c_str(), name == g_selected) && name != g_selected)
				{
					g_selected   = name;
					g_nameEdited = false;
				}
			}
			ui->EndCombo();
		}

		if (ui->Button("Apply"))
			KeySets::RequestApply(g_selected);
		ItemTooltip(ui, "Switch the keys to the set picked above. Nothing changes until you press this.");

		const bool custom  = KeySets::CustomAvailable();
		const bool builtIn = KeySets::IsBuiltIn(g_selected);

		if (!custom)
		{
			ui->TextDisabled("Saved key sets are unavailable");
		}
		else
		{
			FullWidthItem(ui);
			if (ui->InputTextWithHint("##keysetname", "Name for a set", g_nameBuf, sizeof(g_nameBuf)))
				g_nameEdited = true;

			if (ui->SmallButton("Save as..."))
			{
				if (KeySets::SaveCurrent(g_nameBuf))
				{
					g_selected   = g_nameBuf;
					g_nameEdited = false;
					SetName(KeySets::SuggestName());
				}
			}
			ItemTooltip(ui, "Save the keys as they are now under the name above.");

			ui->SameLine(0.0f, 6.0f);
			ui->BeginDisabled(builtIn || !g_nameEdited);
			if (ui->SmallButton("Rename"))
			{
				if (KeySets::Rename(g_selected, g_nameBuf))
				{
					g_selected   = g_nameBuf;
					g_nameEdited = false;
					SetName(KeySets::SuggestName());
				}
			}
			ui->EndDisabled();
			ui->SameLine(0.0f, 6.0f);
			ui->BeginDisabled(builtIn);
			if (ui->SmallButton("Delete"))
				ui->OpenPopup("##confirmdeleteset", 0);
			ui->EndDisabled();

			if (ui->BeginPopup("##confirmdeleteset", 0))
			{
				ui->Text("Delete this key set?");
				ui->TextDisabled(g_selected.c_str());

				if (ui->Button("Delete"))
				{
					KeySets::Delete(g_selected);
					g_nameEdited = false;
					ui->CloseCurrentPopup();
				}
				ui->SameLine(0.0f, 6.0f);
				if (ui->Button("Cancel"))
					ui->CloseCurrentPopup();

				ui->EndPopup();
			}
		}

		RefreshStatus();
		if (!g_statusText.empty())
		{
			const Rgba& colour = g_statusOk ? kPlayhead : kDanger;
			ui->PushStyleColor(Col_Text, colour.r, colour.g, colour.b, colour.a);
			ui->TextWrapped(g_statusText.c_str());
			ui->PopStyleColor(1);
		}

		ui->PushTextWrapPos(0.0f);
		ui->TextDisabled("Apply takes effect at once. Single keys can still be changed on the "
		                 "loader's Config tab.");
		ui->PopTextWrapPos();
		ui->Spacing();
	}
}
