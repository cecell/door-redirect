#include "Risk.h"

#include "Game.h"

#include <excpt.h>

// 0.10 risk checks, game side. Rules (RISK_SPEC.md): R1 alias-forced, R2 door-script, R3 quest-property, R4 dest-watched-location,
// R5 trigger-near, R6 arrival-side, R7 jail-wait-marker, R8 linked-ref-user, R9 package-target, R10 state-gated, R11 origin-watched,
// R12 location-property. What each one reads is listed in README.md ("Risky doors") and in the report that came with 0.10.
//
// Reads that follow pointers the game owns but CommonLib doesn't describe fully (script type info, script property values, condition
// lists, package location data) are done in small functions guarded by __try/__except, which fill plain arrays only. A bad pointer
// then costs one finding, not the game.
namespace Risk
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		double Ms(Clock::time_point a_since)
		{
			return std::chrono::duration<double, std::milli>(Clock::now() - a_since).count();
		}

		constexpr std::string_view kThis = "this door";
		constexpr std::string_view kThe = "the door";

		bool StartsWithNoCase(std::string_view a_text, std::string_view a_prefix)
		{
			return a_text.size() >= a_prefix.size() &&
			       std::ranges::equal(a_text.substr(0, a_prefix.size()), a_prefix, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
		}

		// ---- names: a form's editor ID is its own, else po3's map. The map is searched once per report for all the forms that need it
		// (pointer comparison only, never dereferenced: it holds stale pointers), so a marker stands in until then.
		class Namer
		{
		public:
			std::string Edid(const RE::TESForm* a_form)
			{
				if (!a_form) {
					return {};
				}
				if (const auto* own = a_form->GetFormEditorID(); own && *own) {
					return own;
				}
				for (std::size_t i = 0; i < _pending.size(); ++i) {
					if (_pending[i] == a_form) {
						return std::format("\x01{}\x02", i);
					}
				}
				_pending.push_back(a_form);
				return std::format("\x01{}\x02", _pending.size() - 1);
			}

			Risks::FormText Text(const RE::TESForm* a_form)
			{
				Risks::FormText text;
				if (!a_form) {
					return text;
				}
				const auto* file = a_form->GetFile(0);
				if (file) {
					text.plugin = file->GetFilename();
					text.id = a_form->GetFormID() & (file->IsLight() ? 0xFFFu : 0xFFFFFFu);
				} else {
					text.id = a_form->GetFormID();
				}
				text.edid = Edid(a_form);
				return text;
			}

			std::string Describe(std::string_view a_kind, const RE::TESForm* a_form)
			{
				return Risks::Describe(a_kind, Text(a_form));
			}

			// Replaces the markers in every text of the report.
			void Resolve(Report& a_report)
			{
				if (_pending.empty()) {
					return;
				}
				std::vector<std::string> names(_pending.size());
				{
					const auto& [map, lock] = RE::TESForm::GetAllFormsByEditorID();
					const RE::BSReadLockGuard guard{ lock };
					if (map) {
						for (const auto& [key, form] : *map) {
							for (std::size_t i = 0; i < _pending.size(); ++i) {
								if (_pending[i] == form && names[i].empty()) {
									names[i] = key.c_str();
									break;
								}
							}
						}
					}
				}
				for (auto& finding : a_report.findings) {
					finding.text = Substitute(finding.text, names);
				}
				for (auto& note : a_report.notes) {
					note = Substitute(note, names);
				}
			}

		private:
			static std::string Substitute(const std::string& a_text, const std::vector<std::string>& a_names)
			{
				if (a_text.find('\x01') == std::string::npos) {
					return a_text;
				}
				std::string out;
				for (std::size_t i = 0; i < a_text.size(); ++i) {
					if (a_text[i] != '\x01') {
						out += a_text[i];
						continue;
					}
					const auto end = a_text.find('\x02', i);
					std::size_t index = 0;
					if (end == std::string::npos || std::from_chars(a_text.data() + i + 1, a_text.data() + end, index).ec != std::errc{} || index >= a_names.size()) {
						continue;
					}
					if (a_names[index].empty()) {
						if (!out.empty() && out.back() == ' ') {
							out.pop_back();
						}
					} else {
						out += a_names[index];
					}
					i = end;
				}
				return out;
			}

			std::vector<const RE::TESForm*> _pending;
		};

		// ---- the Papyrus VM

		struct VmAccess
		{
			RE::BSScript::Internal::VirtualMachine* vm{ nullptr };
			RE::BSScript::IObjectHandlePolicy*      policy{ nullptr };
			explicit operator bool() const { return vm && policy; }
		};

		// SkyrimVM -> its VM implementation. The implementation is checked against the class's vtable (so a layout that differs on some
		// game version gives "no VM" instead of garbage); its attachedScripts (+0x93A8) / lock (+0x93A0) / handlePolicy (+0x90) were
		// checked in the 1.6.1170 and 1.7.104 executables (FindBoundObject, ID 104792, and slot 0x2D, ID 104810).
		VmAccess Vm()
		{
			static bool s_complained = false;
			auto*       skyrimVm = RE::SkyrimVM::GetSingleton();
			auto*       impl = skyrimVm ? skyrimVm->GetVMRuntimeData().impl.get() : nullptr;
			if (!impl) {
				return {};
			}
			const REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_BSScript__Internal__VirtualMachine[0] };
			if (*reinterpret_cast<const std::uintptr_t*>(impl) != vtable.address()) {
				if (!s_complained) {
					s_complained = true;
					SKSE::log::warn("Risk: the Papyrus VM object isn't the layout this version expects; script rules are off");
				}
				return {};
			}
			auto* vm = static_cast<RE::BSScript::Internal::VirtualMachine*>(impl);
			return { vm, vm->handlePolicy };
		}

		RE::VMHandle HandleOf(const VmAccess& a_vm, const RE::TESForm* a_form)
		{
			return a_vm && a_form ? a_vm.policy->GetHandleForObject(a_form->GetFormType(), a_form) : 0;
		}

		constexpr int kMaxFuncs = 192;
		struct RawScript
		{
			const char* name{ nullptr };
			bool        known{ false };
			int         count{ 0 };
			const char* funcs[kMaxFuncs]{};
		};

		// The script's own functions along its extends chain (empty and native ones are the base classes' stubs, not handlers).
		bool ReadScriptRaw(const RE::BSScript::Object* a_obj, RawScript* a_out)
		{
			__try {
				const auto* type = a_obj->GetTypeInfo();
				if (!type) {
					return false;
				}
				a_out->name = type->GetName();
				a_out->known = type->IsLinkedValid();
				for (const auto* t = type; t && t->IsLinkedValid() && a_out->count < kMaxFuncs; t = t->GetParent()) {
					const auto* members = t->GetMemberFuncIter();
					for (std::uint32_t i = 0; i < t->GetNumMemberFuncs() && a_out->count < kMaxFuncs; ++i) {
						const auto* fn = members[i].func.get();
						if (fn && !fn->GetIsNative() && !fn->GetIsEmpty()) {
							a_out->funcs[a_out->count++] = fn->GetName().c_str();
						}
					}
					const auto* states = t->GetNamedStateIter();
					for (std::uint32_t s = 0; s < t->GetNumNamedStates(); ++s) {
						const auto* funcs = states[s].GetFuncIter();
						for (std::uint32_t i = 0; i < states[s].GetNumFuncs() && a_out->count < kMaxFuncs; ++i) {
							const auto* fn = funcs[i].func.get();
							if (fn && !fn->GetIsNative() && !fn->GetIsEmpty()) {
								a_out->funcs[a_out->count++] = fn->GetName().c_str();
							}
						}
					}
				}
				return a_out->name != nullptr;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return false;
			}
		}

		constexpr int kMaxProps = 1536;
		struct RawProp
		{
			const char*   name;
			std::uint64_t handle;
		};

		// The object-valued properties of a script object (a form-valued property holds an object whose handle names the form),
		// arrays of objects too (first 128 elements). Reads the variables' bits directly: no reference counting.
		bool ReadPropsRaw(const RE::BSScript::Object* a_obj, RawProp* a_out, int* a_count)
		{
			__try {
				*a_count = 0;
				const auto* type = a_obj->GetTypeInfo();
				if (!type || !type->IsLinkedValid()) {
					return false;
				}
				const std::uint32_t total = type->GetTotalNumVariables() + 3;
				for (const auto* t = type; t && t->IsLinkedValid(); t = t->GetParent()) {
					const auto* props = t->GetPropertyIter();
					for (std::uint32_t i = 0; i < t->GetNumProperties(); ++i) {
						const std::uint32_t index = props[i].info.autoVarIndex;
						if (index >= total) {
							continue;
						}
						const auto&       var = a_obj->variables[index];
						const std::uintptr_t bits = reinterpret_cast<const std::uintptr_t*>(&var)[1];
						if (!bits) {
							continue;
						}
						if (var.IsObject()) {
							const auto handle = reinterpret_cast<const RE::BSScript::Object*>(bits)->handle;
							if (handle && *a_count < kMaxProps) {
								a_out[(*a_count)++] = { props[i].name.c_str(), handle };
							}
						} else if (var.IsObjectArray()) {
							const auto* array = reinterpret_cast<const RE::BSScript::Array*>(bits);
							const auto  n = std::min<std::uint32_t>(array->size(), 128);
							for (std::uint32_t k = 0; k < n && *a_count < kMaxProps; ++k) {
								const std::uintptr_t element = reinterpret_cast<const std::uintptr_t*>(&(*array)[k])[1];
								if (element) {
									const auto handle = reinterpret_cast<const RE::BSScript::Object*>(element)->handle;
									if (handle) {
										a_out[(*a_count)++] = { props[i].name.c_str(), handle };
									}
								}
							}
						}
					}
				}
				return true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return false;
			}
		}

		// The location-ish form parameters of a condition list (cells for GetInCell, locations for GetInCurrentLoc and GetIsEditorLocation),
		// as raw pointer bits: they are only ever compared with the pointers (or form IDs) of the cells and locations being asked about.
		bool ReadConditionKeys(const RE::TESCondition* a_condition, std::uintptr_t* a_out, int a_cap, int* a_count)
		{
			__try {
				*a_count = 0;
				if (!a_condition) {
					return true;
				}
				using ID = RE::FUNCTION_DATA::FunctionID;
				int guard = 0;
				for (const auto* item = a_condition->head; item && guard++ < 1024; item = item->next) {
					const auto function = item->data.functionData.function.get();
					if (function == ID::kGetInCell || function == ID::kGetInCurrentLoc || function == ID::kGetIsEditorLocation) {
						const auto* param = item->data.functionData.params[0];
						if (param && *a_count < a_cap) {
							a_out[(*a_count)++] = reinterpret_cast<std::uintptr_t>(param);
						}
					}
				}
				return true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return false;
			}
		}

		// A package's reference location / target (as raw bits of the union: a form pointer or a reference handle).
		struct RawPackage
		{
			std::uint64_t bits[2]{};
			int           count{ 0 };
		};
		bool ReadPackageRaw(const RE::TESPackage* a_package, RawPackage* a_out)
		{
			__try {
				a_out->count = 0;
				if (const auto* location = a_package->packLoc; location && location->locType.get() == RE::PackageLocation::Type::kNearReference) {
					a_out->bits[a_out->count++] = *reinterpret_cast<const std::uint64_t*>(&location->data);
				}
				if (const auto* target = a_package->packTarg; target && target->targType == 0) {
					a_out->bits[a_out->count++] = *reinterpret_cast<const std::uint64_t*>(&target->target);
				}
				return true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return false;
			}
		}

		// ---- the scans, once per session

		// A reference handle (32 bits) as a key next to form pointers (below 2^47) in the package map.
		constexpr std::uint64_t kHandleTag = 1ull << 63;

		struct AliasHit
		{
			std::uint32_t quest{ 0 };
			std::uint32_t aliasId{ 0 };
			std::string   name;
		};

		struct LocHit
		{
			enum class Kind : std::uint8_t
			{
				kStory,
				kAliasLocation,   // a location alias forced to the location
				kAliasCondition,
				kQuestCondition
			};
			Kind                       kind{ Kind::kQuestCondition };
			std::uint32_t              owner{ 0 };   // the quest (alias and quest conditions), or the story-manager node that has the condition
			std::uint32_t              aliasId{ 0 };
			std::string                aliasName;
			std::uint32_t              root{ 0 };    // story: the Change Location event node
			std::vector<std::uint32_t> quests;       // story: the quests below the node (first few)
			std::size_t                questTotal{ 0 };
		};

		struct PropHit
		{
			std::uint32_t quest{ 0 };
			std::uint32_t script{ 0 };  // into Scans::names
			std::uint32_t prop{ 0 };
		};

		struct Scans
		{
			bool                                                           built{ false };
			bool                                                           vmOk{ false };
			std::unordered_map<std::uint32_t, std::vector<AliasHit>>       aliasByRef;     // forced fill, by reference handle
			std::unordered_map<std::uintptr_t, std::vector<LocHit>>        watched;        // cell / location raw bits -> who watches it
			std::unordered_set<std::uintptr_t>                             parentLocations;
			std::unordered_multimap<std::uint64_t, PropHit>                props;          // object property values, by VM handle
			std::vector<std::string>                                       names;
			std::unordered_map<std::string, std::uint32_t>                 nameIndex;
			std::unordered_multimap<std::uintptr_t, std::uint32_t>         jail;           // faction JAIL marker (raw pointer) -> faction
			std::unordered_multimap<std::uintptr_t, std::uint32_t>         wait;
			std::unordered_multimap<std::uint64_t, std::uint32_t>          packageRefs;    // raw union bits -> package
			std::size_t                                                    quests{ 0 }, aliases{ 0 }, scripts{ 0 }, propValues{ 0 }, storyNodes{ 0 }, factions{ 0 }, packages{ 0 };
			std::string                                                    line;
		};

		Scans g_scans;

		std::uint32_t Intern(Scans& a_scans, const char* a_text)
		{
			const std::string text = a_text ? a_text : "";
			if (const auto it = a_scans.nameIndex.find(text); it != a_scans.nameIndex.end()) {
				return it->second;
			}
			const auto index = static_cast<std::uint32_t>(a_scans.names.size());
			a_scans.names.push_back(text);
			a_scans.nameIndex.emplace(text, index);
			return index;
		}

		void AddWatchKeys(Scans& a_scans, const RE::TESCondition* a_condition, const LocHit& a_template)
		{
			std::uintptr_t keys[64];
			int            count = 0;
			if (!ReadConditionKeys(a_condition, keys, 64, &count)) {
				return;
			}
			for (int i = 0; i < count; ++i) {
				auto& hits = a_scans.watched[keys[i]];
				if (hits.size() < 16) {
					hits.push_back(a_template);
				}
			}
		}

		void CollectQuests(const RE::BGSStoryManagerNodeBase* a_node, LocHit& a_hit, int a_depth, std::unordered_set<const void*>& a_visited)
		{
			if (!a_node || a_depth > 24 || !a_visited.insert(a_node).second) {
				return;
			}
			switch (a_node->GetFormType()) {
			case RE::FormType::StoryManagerQuestNode:
				for (const auto* quest : static_cast<const RE::BGSStoryManagerQuestNode*>(a_node)->quests) {
					if (quest) {
						++a_hit.questTotal;
						if (a_hit.quests.size() < 4) {
							a_hit.quests.push_back(quest->GetFormID());
						}
					}
				}
				break;
			case RE::FormType::StoryManagerBranchNode:
			case RE::FormType::StoryManagerEventNode:
				for (const auto* child : static_cast<const RE::BGSStoryManagerBranchNode*>(a_node)->children) {
					CollectQuests(child, a_hit, a_depth + 1, a_visited);
				}
				break;
			default:
				break;
			}
		}

		void WalkStory(Scans& a_scans, const RE::BGSStoryManagerNodeBase* a_node, const RE::BGSStoryManagerEventNode* a_root, int a_depth, std::unordered_set<const void*>& a_visited)
		{
			if (!a_node || a_depth > 24 || !a_visited.insert(a_node).second) {
				return;
			}
			++a_scans.storyNodes;
			LocHit hit;
			hit.kind = LocHit::Kind::kStory;
			hit.owner = a_node->GetFormID();
			hit.root = a_root->GetFormID();
			std::unordered_set<const void*> below;
			CollectQuests(a_node, hit, 0, below);
			AddWatchKeys(a_scans, &a_node->conditions, hit);
			if (a_node->GetFormType() == RE::FormType::StoryManagerBranchNode || a_node->GetFormType() == RE::FormType::StoryManagerEventNode) {
				for (const auto* child : static_cast<const RE::BGSStoryManagerBranchNode*>(a_node)->children) {
					WalkStory(a_scans, child, a_root, a_depth + 1, a_visited);
				}
			}
		}

		void Build(Scans& a_scans)
		{
			a_scans = Scans{};
			a_scans.built = true;
			auto* handler = RE::TESDataHandler::GetSingleton();
			if (!handler) {
				return;
			}
			const auto vm = Vm();
			a_scans.vmOk = static_cast<bool>(vm);
			const auto started = Clock::now();

			// Quests: forced aliases, conditions (quest, alias), and (VM) the properties of their scripts.
			const REL::Relocation<std::uintptr_t> refVtable{ RE::VTABLE_BGSRefAlias[0] };
			const REL::Relocation<std::uintptr_t> locVtable{ RE::VTABLE_BGSLocAlias[0] };
			auto                                  t = Clock::now();
			for (auto* quest : handler->GetFormArray<RE::TESQuest>()) {
				if (!quest) {
					continue;
				}
				++a_scans.quests;
				LocHit questHit;
				questHit.kind = LocHit::Kind::kQuestCondition;
				questHit.owner = quest->GetFormID();
				AddWatchKeys(a_scans, &quest->objConditions, questHit);
				AddWatchKeys(a_scans, &quest->storyManagerConditions, questHit);
				for (auto* alias : quest->aliases) {
					if (!alias) {
						continue;
					}
					++a_scans.aliases;
					const auto vtable = *reinterpret_cast<const std::uintptr_t*>(alias);
					LocHit     aliasHit;
					aliasHit.kind = LocHit::Kind::kAliasCondition;
					aliasHit.owner = quest->GetFormID();
					aliasHit.aliasId = alias->aliasID;
					aliasHit.aliasName = alias->aliasName.c_str();
					if (vtable == refVtable.address()) {
						auto* ref = static_cast<RE::BGSRefAlias*>(alias);
						if (ref->fillType.get() == RE::BGSBaseAlias::FILL_TYPE::kForced) {
							if (const auto handle = ref->fillData.forced.forcedRef.native_handle()) {
								a_scans.aliasByRef[handle].push_back({ quest->GetFormID(), alias->aliasID, alias->aliasName.c_str() });
							}
						}
						AddWatchKeys(a_scans, ref->conditions, aliasHit);
					} else if (vtable == locVtable.address()) {
						auto* location = static_cast<RE::BGSLocAlias*>(alias);
						AddWatchKeys(a_scans, location->conditions, aliasHit);
						// A forced location (ALFL): BGSLocAlias::Load stores its form ID at +0x28 and InitItem turns that into the form's pointer
						// (both builds, checked in the executables); fillType (+0x20) is 1 for it.
						if (location->fillType.get() == RE::BGSBaseAlias::FILL_TYPE::kForced && location->unk28) {
							LocHit forced = aliasHit;
							forced.kind = LocHit::Kind::kAliasLocation;
							auto& hits = a_scans.watched[static_cast<std::uintptr_t>(location->unk28)];
							if (hits.size() < 16) {
								hits.push_back(std::move(forced));
							}
						}
					}
				}
			}
			const double aliasMs = Ms(t);

			// Story manager: Change Location (CLOC) event nodes and everything below.
			t = Clock::now();
			for (const auto* node : handler->GetFormArray<RE::BGSStoryManagerEventNode>()) {
				if (!node || !node->event || std::memcmp(node->event->uniqueID, "CLOC", 4) != 0) {
					continue;
				}
				std::unordered_set<const void*> visited;
				WalkStory(a_scans, node, node, 0, visited);
			}
			const double storyMs = Ms(t);

			// Locations that are another location's parent (hold-wide: too broad to be a risk).
			for (const auto* location : handler->GetFormArray<RE::BGSLocation>()) {
				if (location && location->parentLoc) {
					a_scans.parentLocations.insert(reinterpret_cast<std::uintptr_t>(location->parentLoc));
					a_scans.parentLocations.insert(location->parentLoc->GetFormID());
				}
			}

			// Quest script properties (VM): the objects the quests' scripts hold.
			t = Clock::now();
			if (vm) {
				static RawProp rawProps[kMaxProps];
				for (auto* quest : handler->GetFormArray<RE::TESQuest>()) {
					const auto handle = HandleOf(vm, quest);
					if (!quest || !handle) {
						continue;
					}
					std::vector<RE::BSTSmartPointer<RE::BSScript::Object>> objects;
					{
						const RE::BSSpinLockGuard guard{ vm.vm->attachedScriptsLock };
						const auto                it = vm.vm->attachedScripts.find(handle);
						if (it == vm.vm->attachedScripts.end()) {
							continue;
						}
						for (const auto& attached : it->second) {
							if (auto* object = attached.get()) {
								objects.emplace_back(object);
							}
						}
					}
					for (const auto& object : objects) {
						int count = 0;
						if (!ReadPropsRaw(object.get(), rawProps, &count)) {
							continue;
						}
						++a_scans.scripts;
						RawScript script;
						const char* scriptName = ReadScriptRaw(object.get(), &script) ? script.name : "";
						const auto  scriptIndex = Intern(a_scans, scriptName);
						for (int i = 0; i < count; ++i) {
							if (rawProps[i].handle == handle) {
								continue;
							}
							a_scans.props.emplace(rawProps[i].handle, PropHit{ quest->GetFormID(), scriptIndex, Intern(a_scans, rawProps[i].name) });
							++a_scans.propValues;
						}
					}
				}
			}
			const double propMs = Ms(t);

			// Crime factions' JAIL / WAIT markers.
			t = Clock::now();
			for (const auto* faction : handler->GetFormArray<RE::TESFaction>()) {
				if (!faction) {
					continue;
				}
				++a_scans.factions;
				if (faction->crimeData.factionJailMarker) {
					a_scans.jail.emplace(reinterpret_cast<std::uintptr_t>(faction->crimeData.factionJailMarker), faction->GetFormID());
				}
				if (faction->crimeData.factionWaitMarker) {
					a_scans.wait.emplace(reinterpret_cast<std::uintptr_t>(faction->crimeData.factionWaitMarker), faction->GetFormID());
				}
			}
			const double factionMs = Ms(t);

			// Packages that name one exact reference (location "near reference" or target "specific reference").
			t = Clock::now();
			for (const auto* package : handler->GetFormArray<RE::TESPackage>()) {
				if (!package) {
					continue;
				}
				++a_scans.packages;
				RawPackage raw;
				if (ReadPackageRaw(package, &raw)) {
					for (int i = 0; i < raw.count; ++i) {
						if (raw.bits[i]) {
							a_scans.packageRefs.emplace(raw.bits[i], package->GetFormID());                                      // a form pointer
							a_scans.packageRefs.emplace(kHandleTag | (raw.bits[i] & 0xFFFFFFFFull), package->GetFormID());  // a reference handle (the low 32 bits)
						}
					}
				}
			}
			const double packageMs = Ms(t);

			a_scans.line = std::format(
				"Risk scans took {:.1f} ms: aliases/conditions {:.1f} ms ({} quests, {} aliases, {} forced), story manager {:.1f} ms ({} nodes), quest script properties {:.1f} ms ({}, {} scripts, {} object values), factions {:.1f} ms ({}), packages {:.1f} ms ({}).",
				Ms(started), aliasMs, a_scans.quests, a_scans.aliases, a_scans.aliasByRef.size(), storyMs, a_scans.storyNodes, propMs, vm ? "VM read" : "VM not usable, skipped", a_scans.scripts, a_scans.propValues,
				factionMs, a_scans.factions, packageMs, a_scans.packages);
			SKSE::log::info("{}", a_scans.line);
		}

		Scans& EnsureScans(Report& a_report)
		{
			if (!g_scans.built) {
				Build(g_scans);
				a_report.scanLine = g_scans.line;
			}
			return g_scans;
		}

		// ---- scripts on a form

		struct ScriptInfo
		{
			std::string              name;
			std::vector<std::string> events;  // the ones worth listing
			bool                     known{ false };
			std::string              eventText() const
			{
				std::string text;
				for (const auto& e : events) {
					text += (text.empty() ? "" : ",") + e;
				}
				return text;
			}
		};

		std::vector<ScriptInfo> ScriptsOn(const VmAccess& a_vm, const RE::TESForm* a_form)
		{
			std::vector<ScriptInfo> out;
			const auto              handle = HandleOf(a_vm, a_form);
			if (!handle) {
				return out;
			}
			std::vector<RE::BSTSmartPointer<RE::BSScript::Object>> objects;
			{
				const RE::BSSpinLockGuard guard{ a_vm.vm->attachedScriptsLock };
				const auto                it = a_vm.vm->attachedScripts.find(handle);
				if (it == a_vm.vm->attachedScripts.end()) {
					return out;
				}
				for (const auto& attached : it->second) {
					if (auto* object = attached.get()) {
						objects.emplace_back(object);
					}
				}
			}
			for (const auto& object : objects) {
				RawScript raw;
				if (!ReadScriptRaw(object.get(), &raw)) {
					continue;
				}
				ScriptInfo info;
				info.name = raw.name;
				info.known = raw.known;
				std::vector<std::string> all;
				for (int i = 0; i < raw.count; ++i) {
					all.emplace_back(raw.funcs[i]);
				}
				info.events = Risks::ListedEvents(all);
				out.push_back(std::move(info));
			}
			return out;
		}

		// ---- findings

		struct Ctx
		{
			Namer       namer;
			VmAccess    vm;
			Scans*      scans{ nullptr };
			Report*     report{ nullptr };
			std::vector<Risks::Finding> found;

			void Add(Risks::Severity a_severity, std::string_view a_rule, std::string a_text)
			{
				for (const auto& f : found) {
					if (f.rule == a_rule && f.text == a_text) {
						return;
					}
				}
				found.push_back({ a_severity, std::string(a_rule), std::move(a_text) });
			}

			// A finding about the arrival side: rule 6 wrapping what was found there (medium at most).
			void AddArrival(Risks::Severity a_severity, std::string_view a_innerRule, const std::string& a_text)
			{
				Add(std::min(a_severity, Risks::Severity::kMedium), "arrival-side", std::format("{}: {}", a_innerRule, a_text));
			}
		};

		std::string QuestNote(const RE::TESQuest* a_quest)
		{
			if (!a_quest) {
				return {};
			}
			if (a_quest->data.flags.any(RE::QuestFlag::kCompleted)) {
				return std::format(" (quest completed, stage {})", a_quest->currentStage);
			}
			if (a_quest->currentStage > 0 || a_quest->alreadyRun) {
				return std::format(" (quest stage {})", a_quest->currentStage);
			}
			return {};
		}

		bool IsBYOH(const Risks::FormText& a_quest)
		{
			return StartsWithNoCase(a_quest.edid, "BYOH");
		}

		// R1 alias-forced: aliases holding the reference now (ExtraAliasInstanceArray) and quests that force it into an alias.
		// a_forceHandle: the reference's handle (for the quest scan); a_ref may be null (the arrival door isn't in memory).
		void Aliases(Ctx& a_ctx, RE::TESObjectREFR* a_ref, std::uint32_t a_handle, std::string_view a_subject, bool a_arrival)
		{
			const auto add = [&](const RE::TESQuest* quest, std::string_view aliasName, bool current) {
				if (!quest) {
					return;
				}
				const auto text = std::format("{}, alias \"{}\" {} {}{}", a_ctx.namer.Describe("quest", quest), aliasName, current ? "currently holds" : "is forced to", a_subject, QuestNote(quest));
				const auto severity = quest->data.flags.any(RE::QuestFlag::kCompleted) ? Risks::Severity::kMedium : Risks::Severity::kHigh;
				if (a_arrival) {
					a_ctx.AddArrival(severity, "alias-forced", text);
				} else {
					a_ctx.Add(severity, "alias-forced", text);
				}
			};
			if (a_ref) {
				if (const auto* extra = a_ref->extraList.GetByType<RE::ExtraAliasInstanceArray>()) {
					const RE::BSReadLockGuard guard{ extra->lock };
					for (const auto* data : extra->aliases) {
						if (data && data->quest && data->alias) {
							add(data->quest, data->alias->aliasName.c_str(), true);
						}
					}
				}
			}
			if (a_handle) {
				if (const auto it = a_ctx.scans->aliasByRef.find(a_handle); it != a_ctx.scans->aliasByRef.end()) {
					for (const auto& hit : it->second) {
						add(RE::TESForm::LookupByID<RE::TESQuest>(hit.quest), hit.name, false);
					}
				}
			}
		}

		// R2 door-script: scripts on the reference and on its DOOR base.
		void DoorScripts(Ctx& a_ctx, RE::TESObjectREFR* a_door, bool a_arrival)
		{
			if (!a_ctx.vm) {
				return;
			}
			const auto report = [&](const RE::TESForm* a_owner, std::string_view a_what) {
				for (const auto& script : ScriptsOn(a_ctx.vm, a_owner)) {
					const auto severity = Risks::DoorScriptSeverity(script.name, script.events, script.known);
					if (!severity) {
						continue;
					}
					const auto text = std::format("{} has script {}", a_ctx.namer.Describe(a_what, a_owner), Risks::ScriptWithEvents(script.name, script.eventText()));
					if (a_arrival) {
						a_ctx.AddArrival(*severity, "door-script", text);
					} else {
						a_ctx.Add(*severity, "door-script", text);
					}
				}
			};
			report(a_door, "door");
			report(a_door->GetBaseObject(), "door base");
		}

		// R5 trigger-near and R8 linked-ref-user: the references of the door's (attached) cell.
		void CellObjects(Ctx& a_ctx, RE::TESObjectREFR* a_door, std::string_view a_subject, bool a_arrival)
		{
			auto* cell = a_door->GetParentCell();
			if (!cell || !a_ctx.vm) {
				return;
			}
			struct Near
			{
				RE::TESObjectREFR* ref;
				float              distance;
				bool               primitive;
				bool               linksToDoor;
			};
			std::vector<Near> candidates;
			const auto        doorPos = a_door->GetPosition();
			cell->ForEachReference([&](RE::TESObjectREFR* a_ref) {
				if (!a_ref || a_ref == a_door || a_ref->IsDeleted()) {
					return RE::BSContainer::ForEachResult::kContinue;
				}
				Near cand{ a_ref, a_ref->GetPosition().GetDistance(doorPos), a_ref->extraList.HasType(RE::ExtraDataType::kPrimitive), false };
				if (const auto* links = a_ref->extraList.GetByType<RE::ExtraLinkedRef>()) {
					for (const auto& link : links->linkedRefs) {
						if (link.refr == a_door) {
							cand.linksToDoor = true;
						}
					}
				}
				if ((cand.primitive && cand.distance <= 512.0f) || cand.linksToDoor) {
					candidates.push_back(cand);
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
			std::ranges::sort(candidates, {}, &Near::distance);

			std::size_t triggers = 0, skipped = 0;
			for (const auto& c : candidates) {
				auto scripts = ScriptsOn(a_ctx.vm, c.ref);
				for (auto& more : ScriptsOn(a_ctx.vm, c.ref->GetBaseObject())) {
					scripts.push_back(std::move(more));
				}
				std::erase_if(scripts, [](const ScriptInfo& s) { return !Risks::TriggerScriptReported(s.name); });
				if (c.primitive && c.distance <= 512.0f && !scripts.empty()) {
					if (++triggers > 8) {
						++skipped;
						continue;
					}
					const auto& first = scripts.front();
					auto        text = Risks::TriggerText(a_ctx.namer.Text(c.ref), first.name, first.eventText(), static_cast<int>(std::lround(c.distance)), a_subject);
					if (scripts.size() > 1) {
						text += std::format(" (+{} more script(s))", scripts.size() - 1);
					}
					if (a_arrival) {
						a_ctx.AddArrival(Risks::Severity::kMedium, "trigger-near", text);
					} else {
						a_ctx.Add(Risks::Severity::kMedium, "trigger-near", text);
					}
				}
				if (c.linksToDoor) {
					const bool strong = !scripts.empty() || c.primitive;
					auto       text = std::format("{} links to {}{}", a_ctx.namer.Describe("reference", c.ref), a_subject,
						 scripts.empty() ? (c.primitive ? " and is a trigger" : "") : std::format(" and has script {}", Risks::ScriptWithEvents(scripts.front().name, scripts.front().eventText())));
					if (a_arrival) {
						a_ctx.AddArrival(strong ? Risks::Severity::kMedium : Risks::Severity::kLow, "linked-ref-user", text);
					} else {
						a_ctx.Add(strong ? Risks::Severity::kMedium : Risks::Severity::kLow, "linked-ref-user", text);
					}
				}
			}
			if (skipped) {
				a_ctx.Add(Risks::Severity::kMedium, a_arrival ? "arrival-side" : "trigger-near", std::format("(+{} more scripted trigger(s) within 512 units of {})", skipped, a_subject));
			}
		}

		// R8, the other direction: the door's own links to other references.
		void OutgoingLinks(Ctx& a_ctx, RE::TESObjectREFR* a_door)
		{
			const auto* links = a_door->extraList.GetByType<RE::ExtraLinkedRef>();
			if (!links) {
				return;
			}
			for (const auto& link : links->linkedRefs) {
				if (!link.refr) {
					continue;
				}
				auto scripts = ScriptsOn(a_ctx.vm, link.refr);
				std::erase_if(scripts, [](const ScriptInfo& s) { return !Risks::TriggerScriptReported(s.name); });
				const bool strong = !scripts.empty() || link.refr->extraList.HasType(RE::ExtraDataType::kPrimitive);
				const auto keyword = link.keyword ? a_ctx.namer.Edid(link.keyword) : std::string("(no keyword)");
				a_ctx.Add(strong ? Risks::Severity::kMedium : Risks::Severity::kLow, "linked-ref-user",
					std::format("this door links ({}) to {}{}", keyword, a_ctx.namer.Describe("reference", link.refr),
						scripts.empty() ? (strong ? " (a trigger)" : "") : std::format(" which has script {}", Risks::ScriptWithEvents(scripts.front().name, scripts.front().eventText()))));
			}
		}

		// R3 quest-property: a quest script property holds this door.
		void Properties(Ctx& a_ctx, const RE::TESForm* a_form, std::string_view a_what, std::string_view a_rule, bool a_arrival)
		{
			const auto handle = HandleOf(a_ctx.vm, a_form);
			if (!handle) {
				return;
			}
			const auto range = a_ctx.scans->props.equal_range(handle);
			std::size_t shown = 0, total = 0;
			for (auto it = range.first; it != range.second; ++it) {
				++total;
				if (shown >= 6) {
					continue;
				}
				const auto* quest = RE::TESForm::LookupByID<RE::TESQuest>(it->second.quest);
				if (!quest) {
					continue;
				}
				++shown;
				const auto text = std::format("{}, script {}, property \"{}\" holds {}", a_ctx.namer.Describe("quest", quest), a_ctx.scans->names[it->second.script],
					a_ctx.scans->names[it->second.prop], a_what);
				const auto quest0 = a_ctx.namer.Text(quest);
				const auto severity = IsBYOH(quest0) ? Risks::Severity::kLow : (a_rule == "quest-property" ? Risks::Severity::kHigh : Risks::Severity::kMedium);
				if (a_arrival) {
					a_ctx.AddArrival(severity, a_rule, text);
				} else {
					a_ctx.Add(severity, a_rule, text);
				}
			}
			if (total > shown) {
				a_ctx.Add(Risks::Severity::kLow, a_rule, std::format("(+{} more script property value(s) hold {})", total - shown, a_what));
			}
		}

		RE::BGSLocation* LocationOf(const RE::TESObjectCELL* a_cell)
		{
			const auto* extra = a_cell ? a_cell->extraList.GetByType<RE::ExtraLocation>() : nullptr;
			return extra ? extra->location : nullptr;
		}

		bool IsParentLocation(const Scans& a_scans, const RE::BGSLocation* a_location)
		{
			return a_location && (a_scans.parentLocations.contains(reinterpret_cast<std::uintptr_t>(a_location)) || a_scans.parentLocations.contains(a_location->GetFormID()));
		}

		std::string QuestList(Ctx& a_ctx, const std::vector<std::uint32_t>& a_ids, std::size_t a_total)
		{
			std::string text;
			for (const auto id : a_ids) {
				text += (text.empty() ? "" : ", ") + a_ctx.namer.Describe("quest", RE::TESForm::LookupByID(id));
			}
			if (a_total > a_ids.size()) {
				text += std::format(" (+{} more)", a_total - a_ids.size());
			}
			return text;
		}

		// R4 / R11: the story manager, quest aliases or quest conditions watch this cell or location.
		void Watched(Ctx& a_ctx, const RE::TESForm* a_place, std::string_view a_kind, std::string_view a_role, std::string_view a_rule)
		{
			if (!a_place) {
				return;
			}
			std::vector<const LocHit*> hits;
			for (const auto key : { reinterpret_cast<std::uintptr_t>(a_place), static_cast<std::uintptr_t>(a_place->GetFormID()) }) {
				if (const auto it = a_ctx.scans->watched.find(key); it != a_ctx.scans->watched.end()) {
					for (const auto& hit : it->second) {
						hits.push_back(&hit);
					}
				}
			}
			if (hits.empty()) {
				return;
			}
			std::string text = std::format("{} ({}) is watched by ", a_ctx.namer.Describe(a_kind, a_place), a_role);
			std::size_t shown = 0;
			for (const auto* hit : hits) {
				if (shown == 3) {
					text += std::format("; (+{} more)", hits.size() - shown);
					break;
				}
				if (shown++) {
					text += "; ";
				}
				switch (hit->kind) {
				case LocHit::Kind::kStory:
					text += std::format("story-manager Change Location node {} -> {}", a_ctx.namer.Describe("node", RE::TESForm::LookupByID(hit->owner)),
						hit->quests.empty() ? std::string("(no quests found below it)") : QuestList(a_ctx, hit->quests, hit->questTotal));
					break;
				case LocHit::Kind::kAliasLocation:
					text += std::format("alias \"{}\" of {} (the location is forced into it)", hit->aliasName, a_ctx.namer.Describe("quest", RE::TESForm::LookupByID(hit->owner)));
					break;
				case LocHit::Kind::kAliasCondition:
					text += std::format("the conditions of alias \"{}\" of {}", hit->aliasName, a_ctx.namer.Describe("quest", RE::TESForm::LookupByID(hit->owner)));
					break;
				default:
					text += std::format("the conditions of {}", a_ctx.namer.Describe("quest", RE::TESForm::LookupByID(hit->owner)));
					break;
				}
			}
			a_ctx.Add(Risks::Severity::kMedium, a_rule, text);
		}

		// R10 state-gated.
		void State(Ctx& a_ctx, RE::TESObjectREFR* a_door)
		{
			if (a_door->IsDisabled()) {
				a_ctx.Add(Risks::Severity::kLow, "state-gated", "this door is disabled (initially disabled, or switched off by a script or quest)");
			}
			if (const auto* parent = a_door->extraList.GetByType<RE::ExtraEnableStateParent>()) {
				const auto ref = parent->parent.get();
				a_ctx.Add(Risks::Severity::kLow, "state-gated",
					std::format("this door is enabled or disabled together with {}", ref ? a_ctx.namer.Describe("reference", ref.get()) : std::string("a reference that isn't in memory")));
			}
			if (const auto* owner = a_door->extraList.GetByType<RE::ExtraOwnership>(); owner && owner->owner) {
				a_ctx.Add(Risks::Severity::kLow, "state-gated", std::format("this door is owned by {}", a_ctx.namer.Describe("form", owner->owner)));
			}
			if (const auto* lock = a_door->extraList.GetByType<RE::ExtraLock>(); lock && lock->lock) {
				const auto* data = lock->lock;
				const bool  locked = data->flags.any(RE::REFR_LOCK::Flag::kLocked);
				const auto  level = static_cast<std::uint8_t>(data->baseLevel);
				a_ctx.Add(Risks::Severity::kLow, "state-gated",
					std::format("this door has a lock ({}, {}{})", locked ? "locked" : "unlocked", level == 255 ? "requires a key" : std::format("level {}", level),
						data->key ? std::format(", key {}", a_ctx.namer.Describe("key", data->key)) : std::string{}));
			}
		}

		// R7 jail-wait-marker, R9 package-target.
		void Markers(Ctx& a_ctx, RE::TESObjectREFR* a_door)
		{
			const auto key = reinterpret_cast<std::uintptr_t>(a_door);
			const auto pair = [&](const auto& a_map, std::string_view a_what) {
				const auto range = a_map.equal_range(key);
				for (auto it = range.first; it != range.second; ++it) {
					a_ctx.Add(Risks::Severity::kMedium, "jail-wait-marker",
						std::format("{} has this door as its {} marker", a_ctx.namer.Describe("faction", RE::TESForm::LookupByID(it->second)), a_what));
				}
			};
			pair(a_ctx.scans->jail, "JAIL");
			pair(a_ctx.scans->wait, "WAIT");

			const std::uint64_t handle = a_door->GetHandle().native_handle();
			for (const std::uint64_t bits : { static_cast<std::uint64_t>(key), kHandleTag | handle }) {
				const auto range = a_ctx.scans->packageRefs.equal_range(bits);
				for (auto it = range.first; it != range.second; ++it) {
					a_ctx.Add(Risks::Severity::kMedium, "package-target",
						std::format("{} has this door as its location or target", a_ctx.namer.Describe("package", RE::TESForm::LookupByID(it->second))));
				}
			}
		}

		// The vanilla table for a door whose cell isn't loaded (own side or arrival side).
		void FromTable(Ctx& a_ctx, std::string_view a_token, bool a_arrival)
		{
			for (const auto& item : Risks::VanillaFor(a_token)) {
				if (item.arrival != a_arrival) {
					continue;
				}
				if (auto finding = Risks::FromVanilla(item, a_arrival ? "the arrival door" : kThe)) {
					a_ctx.Add(finding->severity, finding->rule, finding->text);
				}
			}
		}
	}

	Report Evaluate(RE::TESObjectREFR* a_door)
	{
		Report report;
		if (!a_door) {
			return report;
		}
		auto& scans = EnsureScans(report);
		Ctx   c;
		c.vm = Vm();
		c.scans = &scans;
		c.report = &report;
		if (!c.vm) {
			report.notes.push_back("the Papyrus VM can't be read, so the script rules (door-script, trigger-near, quest-property, location-property, linked-ref-user) were skipped");
		}

		const auto token = Game::FormToken(a_door);
		auto*      cell = a_door->GetParentCell();
		const bool ownLive = cell && cell->IsAttached();

		RE::RefHandle partnerHandle = 0;
		const auto    partner = Game::LinkedDoor(a_door, &partnerHandle);
		auto*         partnerCell = partner ? partner->GetParentCell() : nullptr;
		const auto    arrivalName = partner ? std::format("the arrival door {}", Game::FormToken(partner.get())) : std::string("the arrival door");

		// --- this door
		Aliases(c, a_door, a_door->GetHandle().native_handle(), kThis, false);
		if (c.vm) {
			Properties(c, a_door, kThis, "quest-property", false);
		}
		if (ownLive && c.vm) {
			DoorScripts(c, a_door, false);
			CellObjects(c, a_door, kThe, false);
			OutgoingLinks(c, a_door);
		} else if (!ownLive) {
			FromTable(c, token, false);
			if (!Risks::VanillaFor(token).empty() || !cell) {
				report.notes.push_back("this door's cell isn't loaded: scripts, triggers and links come from the vanilla catalogue");
			} else {
				report.notes.push_back("this door's cell isn't loaded and the vanilla catalogue doesn't have the door: scripts, triggers and links were not checked");
			}
		}
		Markers(c, a_door);
		State(c, a_door);

		// --- the cell the door is in (the interior you leave)
		if (cell && cell->IsInteriorCell()) {
			Watched(c, cell, "cell", "the cell this door leaves", "origin-watched");
			if (auto* location = LocationOf(cell); location && !IsParentLocation(scans, location)) {
				Watched(c, location, "location", "the location this door leaves", "origin-watched");
			}
			if (c.vm) {
				Properties(c, cell, "the cell this door leaves", "location-property", false);
				if (auto* location = LocationOf(cell); location && !IsParentLocation(scans, location)) {
					Properties(c, location, "the location this door leaves", "location-property", false);
				}
			}
		}

		// --- where the door leads
		if (!partner) {
			report.notes.push_back(partnerHandle ? "the arrival door isn't in memory, so the destination cell and location aren't known: destination-watched-location and location-property were not checked for the destination (arrival-side comes from the vanilla catalogue, and aliases by handle)"
												: "this door has no teleport data (no arrival door): destination rules were not checked");
			if (partnerHandle) {
				Aliases(c, nullptr, partnerHandle, arrivalName, true);
			}
			FromTable(c, token, true);
		} else {
			Aliases(c, partner.get(), partnerHandle, arrivalName, true);
			if (c.vm) {
				Properties(c, partner.get(), arrivalName, "quest-property", true);
			}
			if (partnerCell && partnerCell->IsAttached() && c.vm) {
				DoorScripts(c, partner.get(), true);
				CellObjects(c, partner.get(), arrivalName, true);
			} else {
				FromTable(c, token, true);
				report.notes.push_back("the arrival door's cell isn't loaded: its scripts, triggers and links come from the vanilla catalogue");
			}
			if (partnerCell && partnerCell->IsInteriorCell()) {
				Watched(c, partnerCell, "cell", "the destination", "dest-watched-location");
				auto* location = LocationOf(partnerCell);
				if (location && !IsParentLocation(scans, location)) {
					Watched(c, location, "location", "the destination", "dest-watched-location");
				} else if (location) {
					report.notes.push_back("the destination's location is a parent (hold-wide) location, which is too broad to count");
				}
				if (c.vm) {
					Properties(c, partnerCell, "the destination cell", "location-property", false);
					if (location && !IsParentLocation(scans, location)) {
						Properties(c, location, "the destination location", "location-property", false);
					}
				}
			}
		}

		report.findings = std::move(c.found);
		Risks::Sort(report.findings);
		c.namer.Resolve(report);
		return report;
	}

	void Invalidate()
	{
		g_scans = Scans{};
	}

	std::string Text(const Report& a_report)
	{
		std::string text;
		const auto  counts = Risks::Count(a_report.findings);
		if (a_report.findings.empty()) {
			text = std::format("DR: Risks: none found ({}).", Risks::kRulesRange);
		} else {
			text = std::format("DR: Risks: {} finding(s): {} high, {} medium, {} low ({}). Written into a patch as '; DR-RISK' comments.", counts.Total(), counts.high, counts.medium, counts.low,
				Risks::kRulesRange);
			for (const auto& finding : a_report.findings) {
				text += std::format("\nDR:   {} {}: {}", Risks::Name(finding.severity), finding.rule, finding.text);
			}
		}
		for (const auto& note : a_report.notes) {
			text += "\nDR: Risks note: " + note;
		}
		if (!a_report.scanLine.empty()) {
			text += "\nDR: " + a_report.scanLine;
		}
		return text;
	}

	std::vector<std::string> CommentLines(const Report& a_report)
	{
		return Risks::CommentLines(a_report.findings);
	}
}
