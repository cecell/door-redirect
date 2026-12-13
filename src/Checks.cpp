#include "Checks.h"

namespace Checks
{
	void DoorMap::Index()
	{
		intoCell.clear();
		inCell.clear();
		for (const auto& [id, door] : doors) {
			if (door.cell) {
				++inCell[door.cell];
			}
			if (door.dest && door.destInterior) {
				intoCell[door.dest].push_back(id);
			}
		}
	}

	namespace
	{
		bool Applies(Rules::Who a_who, bool a_player)
		{
			return a_who == Rules::Who::kAll || (a_player ? a_who == Rules::Who::kPlayer : a_who == Rules::Who::kNpcs);
		}

		// "name_DOOR.ini" -> "name" (the name `dr refresh-risks` takes).
		std::string PatchName(const std::string& a_file)
		{
			constexpr std::string_view suffix = "_DOOR.ini";
			if (a_file.size() > suffix.size() && std::ranges::equal(std::string_view(a_file).substr(a_file.size() - suffix.size()), suffix,
												 [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); })) {
				return a_file.substr(0, a_file.size() - suffix.size());
			}
			return a_file;
		}

		std::string Or(const std::string& a_text, std::string_view a_fallback)
		{
			return a_text.empty() ? std::string(a_fallback) : a_text;
		}
	}

	std::string Where(const Entry& a_entry)
	{
		return std::format("{} {} {}", a_entry.file, a_entry.ini ? "line" : "rule", a_entry.line);
	}

	std::string Result::Summary() const
	{
		return std::format("DR: Checked {} entries: {} problem(s), {} note(s).", entries, problems, notes);
	}

	std::string NoticeText(std::size_t a_problems)
	{
		return std::format("DR: DoorRedirect found {} problem(s) in patch files. Run 'dr check' in the console.", a_problems);
	}

	std::size_t WaysInto(const Input& a_input, std::uint32_t a_cell, bool a_player)
	{
		std::size_t count = 0;
		const std::vector<std::uint32_t>* vanilla = nullptr;
		if (a_input.map) {
			if (const auto it = a_input.map->intoCell.find(a_cell); it != a_input.map->intoCell.end()) {
				vanilla = &it->second;
			}
		}
		// A door whose vanilla link leads into the cell: still a way unless an entry that applies to this audience sends it elsewhere.
		if (vanilla) {
			for (const auto door : *vanilla) {
				const auto it = a_input.redirects.find(door);
				if (it == a_input.redirects.end() || !Applies(it->second.who, a_player) || it->second.destInterior == a_cell) {
					++count;
				}
			}
		}
		// A door redirected into the cell whose vanilla link leads somewhere else (or isn't known).
		for (const auto& [door, redirect] : a_input.redirects) {
			if (redirect.destInterior == a_cell && Applies(redirect.who, a_player) && (!vanilla || std::ranges::find(*vanilla, door) == vanilla->end())) {
				++count;
			}
		}
		return count;
	}

	Result Run(const Input& a_input)
	{
		Result result;
		std::set<std::pair<std::uint32_t, std::uint32_t>> pairs;  // (c) once per door pair
		const auto cellName = [&](std::uint32_t a_id) { return a_input.cellName ? a_input.cellName(a_id) : std::format("{:08X}", a_id); };
		const auto doorName = [&](std::uint32_t a_id) { return a_input.doorName ? a_input.doorName(a_id) : std::format("{:08X}", a_id); };
		const auto add = [&](Kind a_kind, std::string a_text) {
			(a_kind == Kind::kProblem ? result.problems : result.notes)++;
			result.lines.push_back({ a_kind, std::move(a_text) });
		};

		for (const auto& e : a_input.entries) {
			++result.entries;
			const auto where = Where(e);

			// (e) entries that are not in use
			if (e.state == State::kInvalid) {
				add(Kind::kProblem, std::format("DR: {}: entry is not used: {}", where, e.reason));
				continue;
			}
			if (e.state == State::kPending && !e.navPending.empty()) {
				add(Kind::kNote, std::format("DR: {}: door {}: {}: the triangle hasn't been read from the plugin file (it is still being read, or the read failed) and its cell hasn't loaded (the game has a navmesh's data only then), so the winner and the triangle haven't been checked; the entry waits for either.",
					where, e.doorToken, e.navPending));
				continue;
			}
			if (e.state == State::kPending) {
				add(Kind::kNote, std::format("DR: {}: door {}: destination cell {} hasn't loaded yet (an exterior cell exists only once its area has loaded), so the entry waits for it and its position couldn't be checked against that cell.",
					where, e.doorToken, Or(e.destCellToken, "(unknown)")));
				continue;
			}
			const bool active = e.state == State::kActive;
			const DoorRec* rec = nullptr;
			if (a_input.map && e.doorId) {
				if (const auto it = a_input.map->doors.find(e.doorId); it != a_input.map->doors.end()) {
					rec = &it->second;
				}
			}

			// (a) the door was the last way into its vanilla interior destination
			if (active && rec && rec->dest && rec->destInterior && e.destInterior != rec->dest) {
				const bool player = WaysInto(a_input, rec->dest, true) == 0;
				const bool npcs = WaysInto(a_input, rec->dest, false) == 0;
				if (player || npcs) {
					const auto x = cellName(rec->dest);
					add(Kind::kProblem, std::format("DR: {}: door {} was the last way into {}: nothing leads there any more ({}). Its residents can't get home. Add an entry that leads into {} (for example a return door).",
						where, e.doorToken, x, player && npcs ? "both" : (player ? "player" : "NPCs"), x));
				}
			}

			// (b) an interior destination with no door out
			if (e.destInterior && e.destDoors && *e.destDoors == 0) {
				add(Kind::kProblem, std::format("DR: {}: destination {} has no door out.", where, Or(e.destName, cellName(e.destInterior))));
			}

			// (f) 0.9 door-facing / door-away with no door to face
			if (active && !e.facingWord.empty()) {
				if (!e.facingDoor.empty() && !e.facingDoorKnown) {
					add(Kind::kNote, std::format("DR: {}: {}:{} names a door that isn't in memory (its plugin isn't loaded, or no such reference), so the player will face heading 0.", where,
						e.facingWord, e.facingDoor));
				} else if (e.facingDoor.empty() && e.destInterior && e.destDoors && *e.destDoors == 0) {
					add(Kind::kNote, std::format("DR: {}: {} finds no load door in {} (it has none), so the player will face heading 0.", where, e.facingWord, Or(e.destName, cellName(e.destInterior))));
				}
			}

			// (d) an exterior cell named by the entry, and the cell its position is really in
			if (e.namesCell) {
				if (e.cellGrid && e.positionGrid) {
					if (!(*e.cellGrid == *e.positionGrid)) {
						add(Kind::kProblem, std::format("DR: {}: names cell {} but its position is in cell {},{} (that cell is {},{})", where, e.cellName, e.positionGrid->x,
							e.positionGrid->y, e.cellGrid->x, e.cellGrid->y));
					}
				} else {
					add(Kind::kNote, std::format("DR: {}: names cell {}, but whether its position is in that cell couldn't be checked ({}).", where, e.cellName,
						e.cellGrid ? "the position isn't usable" : "the cell isn't known yet"));
				}
			}

			// (g) 0.10 the risks of the door the entry redirects (one summary line; the findings are 'dr door-info' and the comments in the file)
			if (e.risk && (e.risk->high || e.risk->medium)) {
				add(Kind::kNote, std::format("DR: {}: door {}: {} high / {} medium risk(s) (see the comments above the entry, or 'dr door-info {}'){}", where, e.doorToken, e.risk->high,
					e.risk->medium, e.doorToken, e.risk->fromComments ? " [counted from the comments: the door isn't in memory]" : ""));
			}
			if (e.risk && e.risk->outOfDate) {
				add(Kind::kNote, std::format("DR: {}: door {}: risk comments are out of date: run 'dr refresh-risks {}'", where, e.doorToken, PatchName(e.file)));
			}

			// (c) the way back still comes out at the door
			if (active && rec && rec->mutual && rec->linked && rec->dest) {
				const bool leavesDest = rec->destInterior ? e.destInterior != rec->dest : e.destInterior != 0;
				const auto pair = std::minmax(e.doorId, rec->linked);
				if (leavesDest && !a_input.redirects.contains(rec->linked) && pairs.insert(pair).second) {
					add(Kind::kNote, std::format("DR: {}: the way back from {} (door {}) still comes out at {}, which now leads to {}. Consider an entry for {} too.", where,
						cellName(rec->dest), doorName(rec->linked), e.doorToken, Or(e.destName, "another place"), doorName(rec->linked)));
				}
			}
		}
		return result;
	}
}
