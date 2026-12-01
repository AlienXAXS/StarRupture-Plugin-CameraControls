// key_sets_core tests. A console program: the key table, name and validation
// rules, saved-sets store, active-set match and pending request use only the
// standard library, so no game or loader is needed. Every test writes its files
// into a scratch folder next to the executable and removes it afterwards.
#include "key_sets_core.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace CameraControls::KeySets::Core;

static int g_checks = 0;
static int g_failed = 0;

static void Check(bool ok, const char* what)
{
	++g_checks;
	if (!ok)
	{
		++g_failed;
		printf("    FAIL %s\n", what);
	}
}

static fs::path g_root;

// All three, because Windows only marks a file read-only when none is left.
static const fs::perms kWriteBits = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;

static std::string ReadBytes(const fs::path& p)
{
	std::string s;
	FILE* f = nullptr;
	if (fopen_s(&f, p.string().c_str(), "rb") != 0 || !f)
		return s;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		s.append(buf, n);
	fclose(f);
	return s;
}

static void WriteBytes(const fs::path& p, const std::string& s)
{
	FILE* f = nullptr;
	if (fopen_s(&f, p.string().c_str(), "wb") != 0 || !f)
		return;
	fwrite(s.data(), 1, s.size(), f);
	fclose(f);
}

// A fresh scratch folder per test, removed (read-only flag cleared first) at the end.
struct Sandbox
{
	fs::path dir;
	fs::path file;

	Sandbox()
	{
		static int n = 0;
		dir = g_root / ("t" + std::to_string(++n));
		std::error_code ec;
		fs::remove_all(dir, ec);
		fs::create_directories(dir, ec);
		file = dir / "CameraControls-Presets.ini";
	}

	~Sandbox()
	{
		std::error_code ec;
		fs::permissions(file, kWriteBits, fs::perm_options::add, ec);
		fs::remove_all(dir, ec);
	}
};

static Combos Altered(const char* key, const char* combo)
{
	Combos combos = BuiltIn(0).combos;
	combos[FindKey(key)] = combo;
	return combos;
}

static void TestTable()
{
	printf("table and built-ins\n");
	Check(kKeyCount == 26, "26 keys");
	Check(FindKey("DumpProbe") >= 0 && FindKey("Nope") == -1, "FindKey");
	Check(BuiltIn(0).name == "Original" && BuiltIn(1).name == "New", "built-in names");
	Check(BuiltIn(0).combos.size() == 26 && BuiltIn(1).combos.size() == 26, "built-ins cover every key");

	int differ = 0;
	for (int i = 0; i < kKeyCount; ++i)
		if (BuiltIn(0).combos[i] != BuiltIn(1).combos[i])
			++differ;
	Check(differ == 5, "New differs from Original on exactly five keys");
	Check(BuiltIn(1).combos[FindKey("ToggleEditor")] == "Ctrl+Shift+F7", "New ToggleEditor");
	Check(BuiltIn(1).combos[FindKey("TogglePlayback")] == "F5", "New TogglePlayback");
	Check(BuiltIn(1).combos[FindKey("ToggleUI")] == "H", "New ToggleUI");
	Check(BuiltIn(1).combos[FindKey("InsertKeyframe")] == "Insert", "New InsertKeyframe");
	Check(BuiltIn(1).combos[FindKey("DumpProbe")] == "Ctrl+Shift+Home", "New DumpProbe");

	std::string error;
	Check(Validate(BuiltIn(0).combos, error), "Original validates");
	Check(Validate(BuiltIn(1).combos, error), "New validates");
}

static void TestNames()
{
	printf("name rules\n");
	Check(CheckName("My keys").empty(), "plain name ok");
	Check(CheckName("Left-handed (v2)").empty(), "punctuation ok");
	Check(!CheckName("").empty(), "empty refused");
	Check(CheckName(std::string(40, 'a')).empty(), "40 chars ok");
	Check(!CheckName(std::string(41, 'a')).empty(), "41 chars refused");
	Check(!CheckName("a[b").empty() && !CheckName("a]b").empty(), "brackets refused");
	Check(!CheckName("a=b").empty() && !CheckName("a:b").empty(), "= and : refused");
	Check(!CheckName("a\nb").empty() && !CheckName(std::string("a\0b", 3)).empty(), "control characters refused");
	Check(!CheckName(" lead").empty() && !CheckName("trail ").empty(), "edge spaces refused");
	Check(!CheckName("Original").empty() && !CheckName("new").empty() && !CheckName("ORIGINAL").empty(),
	      "built-in names refused, any case");
	Check(IsBuiltInName("nEw") && !IsBuiltInName("Mine"), "IsBuiltInName");
}

static void TestRoundTrip()
{
	printf("save, load, rename, delete\n");
	Sandbox sb;
	Store store;
	Check(store.Load(sb.file.string()), "missing file loads");
	Check(!store.Locked() && store.Count() == 0, "missing file is an empty store");
	Check(!fs::exists(sb.file), "load writes nothing");

	std::string error;
	const Combos left = Altered("FlyForward", "Up");
	Check(store.Save("Left hand", Altered("FlyLeft", "J"), error), "save first");
	Check(store.Save("Arrows", left, error), "save second");
	Check(fs::exists(sb.file) && !fs::exists(sb.file.string() + ".tmp"), "file written, no temp left");

	Store again;
	Check(again.Load(sb.file.string()) && !again.Locked(), "reload");
	Check(again.Count() == 2 && again.At(0).name == "Left hand" && again.At(1).name == "Arrows", "file order kept");
	Check(again.At(1).combos == left && again.At(0).combos == Altered("FlyLeft", "J"), "combos round trip");
	Check(ReadBytes(sb.file).find("[KeySets:Arrows]") != std::string::npos, "section layout");

	Check(again.Save("arrows", Altered("FlyForward", "Home"), error), "save over, other case");
	Check(again.Count() == 2 && again.At(1).name == "arrows" &&
	      again.At(1).combos[FindKey("FlyForward")] == "Home", "overwritten in place");

	Check(again.Rename("Left hand", "Lefty", error), "rename");
	Check(again.At(0).name == "Lefty" && again.At(1).name == "arrows", "rename keeps position");
	Check(again.Rename("lefty", "LEFTY", error), "rename to another case of itself");

	Store third;
	third.Load(sb.file.string());
	Check(third.Count() == 2 && third.At(0).name == "LEFTY", "rename reached the file");

	Check(third.Delete("LEFTY", error), "delete");
	Check(third.Count() == 1 && third.Find("lefty") == nullptr, "deleted");
	Store fourth;
	fourth.Load(sb.file.string());
	Check(fourth.Count() == 1 && fourth.At(0).name == "arrows", "delete reached the file");
	Check(!fourth.Delete("gone", error) && !error.empty(), "delete unknown refused");
	Check(!fourth.Rename("gone", "x", error), "rename unknown refused");
}

static void TestBadNames()
{
	printf("bad and duplicate names\n");
	Sandbox sb;
	Store store;
	store.Load(sb.file.string());
	std::string error;
	const Combos combos = Altered("FlyLeft", "J");

	Check(!store.Save("", combos, error), "empty name");
	Check(!store.Save("a:b", combos, error), "colon");
	Check(!store.Save("Original", combos, error) && !error.empty(), "built-in name on save");
	Check(!fs::exists(sb.file), "refusals write nothing");

	Check(store.Save("One", combos, error) && store.Save("Two", combos, error), "two sets");
	Check(!store.Rename("One", "two", error), "rename onto an existing name, any case");
	Check(!store.Rename("One", "New", error), "rename to a built-in name");
	Check(!store.Rename("One", "bad[", error), "rename to a bad name");
	Check(store.At(0).name == "One" && store.At(1).name == "Two", "refusals leave the sets alone");

	Check(!store.Save("Short", Combos(5), error), "wrong number of combos");
	Combos holed = combos;
	holed[3].clear();
	Check(!store.Save("Holed", holed, error), "empty combo refused on save");

	Check(store.Suggest("My keys") == "My keys", "suggest: free base");
	store.Save("My keys", combos, error);
	Check(store.Suggest("My keys") == "My keys 2", "suggest: second");
	store.Save("My keys 2", combos, error);
	Check(store.Suggest("My keys") == "My keys 3", "suggest: third");
	Check(store.Suggest("Original") == "Original 2", "suggest: built-in base");
	Check(store.Suggest("") == "My keys 3", "suggest: bad base falls back");
	Check(store.Suggest(std::string(40, 'z')).size() <= kMaxNameLen, "suggest: stays within the limit");
}

static void TestFileProblems()
{
	printf("unreadable, malformed and read-only files\n");
	std::string error;

	{
		// A directory where the file should be: exists, cannot be read.
		Sandbox sb;
		fs::create_directories(sb.file);
		Store store;
		Check(!store.Load(sb.file.string()) && store.Locked(), "unreadable file locks the store");
		Check(!store.Problem().empty() && store.Count() == 0, "locked: problem named, nothing listed");
		Check(!store.Save("X", BuiltIn(0).combos, error) && !error.empty(), "locked: save refused");
		Check(!store.Rename("X", "Y", error) && !store.Delete("X", error), "locked: rename and delete refused");
		Check(!store.Suggest("My keys").empty(), "locked: suggest still answers");
		Check(MatchName(store, BuiltIn(1).combos) == "New", "locked: built-ins still match");
		std::error_code ec;
		fs::remove_all(sb.file, ec);
	}

	const std::string good =
		"[KeySets:A]\nFlyLeft=J\n";
	const char* const bad[] = {
		"[Presets:A]\nFlyLeft=J\n",
		"[KeySets:A\nFlyLeft=J\n",
		"[KeySets:A]\nNoSuchKey=J\n",
		"[KeySets:A]\nFlyLeft=J\nFlyLeft=K\n",
		"[KeySets:A]\n[KeySets:a]\n",
		"[KeySets:Original]\n",
		"FlyLeft=J\n",
		"[KeySets:A]\nnot a line\n",
	};
	for (const char* text : bad)
	{
		Sandbox sb;
		WriteBytes(sb.file, text);
		Store store;
		Check(!store.Load(sb.file.string()) && store.Locked(), "malformed file locks the store");
		Check(!store.Save("X", BuiltIn(0).combos, error), "malformed: save refused");
		Check(ReadBytes(sb.file) == text, "malformed: file left untouched");
	}

	{
		Sandbox sb;
		WriteBytes(sb.file, "\xEF\xBB\xBF; note\r\n\r\n" + good);
		Store store;
		Check(store.Load(sb.file.string()) && store.Count() == 1, "BOM, comment and CRLF read");
		Check(store.At(0).combos[FindKey("FlyLeft")] == "J" && store.At(0).combos[FindKey("FlyRight")].empty(),
		      "missing keys read as empty");
		Check(!Validate(store.At(0).combos, error), "a set with missing keys does not validate");
	}

	{
		// Readable but read-only: loads, and every change fails without touching
		// the file or the in-memory sets.
		Sandbox sb;
		Store seed;
		seed.Load(sb.file.string());
		seed.Save("Keep", Altered("FlyLeft", "J"), error);
		const std::string before = ReadBytes(sb.file);

		std::error_code ec;
		fs::permissions(sb.file, kWriteBits, fs::perm_options::remove, ec);

		Store store;
		Check(store.Load(sb.file.string()) && !store.Locked() && store.Count() == 1, "read-only file loads");
		Check(!store.Save("More", Altered("FlyLeft", "K"), error) && !error.empty(), "read-only: save fails");
		Check(!store.Rename("Keep", "Kept", error), "read-only: rename fails");
		Check(!store.Delete("Keep", error), "read-only: delete fails");
		Check(store.Count() == 1 && store.At(0).name == "Keep", "read-only: sets unchanged in memory");
		Check(ReadBytes(sb.file) == before, "read-only: file unchanged");
		Check(!fs::exists(sb.file.string() + ".tmp"), "read-only: no temp left behind");
		Check(MatchName(store, BuiltIn(0).combos) == "Original", "read-only: built-ins work");
	}
}

static void TestCompare()
{
	printf("combo comparison\n");
	Combos a = BuiltIn(1).combos;
	Combos b = a;
	b[FindKey("ToggleEditor")] = "shift+CTRL+f7";
	Check(SameCombos(a, b), "modifier order and case ignored");
	b[FindKey("ToggleEditor")] = "Ctrl+F7";
	Check(!SameCombos(a, b), "different modifiers differ");
	b[FindKey("ToggleEditor")] = "Control+Shift+F7";
	Check(SameCombos(a, b), "Control is Ctrl");
	b.pop_back();
	Check(!SameCombos(a, b), "different length differs");
}

static void TestValidate()
{
	printf("validation\n");
	std::string error;

	Combos dup = BuiltIn(0).combos;
	dup[FindKey("FlyLeft")] = "d";
	Check(!Validate(dup, error) && error.find("FlyLeft") != std::string::npos, "duplicate combo");

	dup = BuiltIn(0).combos;
	dup[FindKey("ToggleEditor")] = "Shift+Ctrl+Home";
	dup[FindKey("DumpProbe")]    = "Ctrl+Shift+HOME";
	Check(!Validate(dup, error), "duplicate with modifiers in another order");

	Combos esc = BuiltIn(0).combos;
	esc[FindKey("ToggleUI")] = "Escape";
	Check(!Validate(esc, error), "bare Escape on another key");
	esc = BuiltIn(0).combos;
	esc[FindKey("ToggleUI")] = "Ctrl+Escape";
	Check(Validate(esc, error), "Escape with a modifier is allowed");
	esc = BuiltIn(0).combos;
	esc[FindKey("ExitPlayback")] = "Escape";
	Check(Validate(esc, error), "ExitPlayback may stay on Escape");

	Combos hole = BuiltIn(0).combos;
	hole[FindKey("PlayPause")].clear();
	Check(!Validate(hole, error) && error.find("PlayPause") != std::string::npos, "missing key");
	Check(!Validate(Combos(3), error), "wrong size");

	Combos mods = BuiltIn(0).combos;
	mods[FindKey("FlyUp")] = "Ctrl+";
	Check(!Validate(mods, error), "modifiers only is not a key");
}

static void TestActive()
{
	printf("active set\n");
	Sandbox sb;
	Store store;
	store.Load(sb.file.string());
	std::string error;
	const Combos mine = Altered("FlyForward", "Up");
	store.Save("Arrows", mine, error);

	Check(MatchName(store, BuiltIn(0).combos) == "Original", "Original");
	Check(MatchName(store, BuiltIn(1).combos) == "New", "New");
	Check(MatchName(store, mine) == "Arrows", "custom");

	Combos reordered = BuiltIn(1).combos;
	reordered[FindKey("ToggleEditor")] = "shift+ctrl+F7";
	Check(MatchName(store, reordered) == "New", "New with modifiers reordered");

	Check(MatchName(store, Altered("FlyForward", "Down")).empty(), "unsaved changes match nothing");
	Check(MatchName(store, Combos(3)).empty(), "wrong size matches nothing");

	store.Rename("Arrows", "Cursor", error);
	Check(MatchName(store, mine) == "Cursor", "follows a rename");
	store.Delete("Cursor", error);
	Check(MatchName(store, mine).empty(), "gone after a delete");
}

static void TestPending()
{
	printf("pending request\n");
	PendingRequest pending;
	std::string name;
	Check(!pending.Take(name), "nothing pending");

	pending.Post("New");
	pending.Post("Original");
	Check(pending.Take(name) && name == "Original", "second request replaces the first");
	Check(!pending.Take(name), "taken once");

	pending.Post("A");
	std::thread other([&pending] { pending.Post("B"); });
	other.join();
	Check(pending.Take(name) && name == "B", "post from another thread");
}

int main(int argc, char** argv)
{
	const fs::path exe = (argc > 0 && argv[0]) ? fs::absolute(fs::path(argv[0])) : fs::current_path();
	g_root = exe.parent_path() / "key_sets_tmp";
	std::error_code ec;
	fs::remove_all(g_root, ec);
	fs::create_directories(g_root, ec);

	TestTable();
	TestNames();
	TestRoundTrip();
	TestBadNames();
	TestFileProblems();
	TestCompare();
	TestValidate();
	TestActive();
	TestPending();

	fs::remove_all(g_root, ec);
	printf("%d checks, %d failed\n", g_checks, g_failed);
	return g_failed ? 1 : 0;
}
