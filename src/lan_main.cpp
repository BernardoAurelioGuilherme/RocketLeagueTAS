#include "bakkesmod/plugin/bakkesmodplugin.h"
#include "bakkesmod/plugin/PluginSettingsWindow.h"
#include "bakkesmod/core/bot_loadout_structs.h"
#include "bakkesmod/wrappers/items/ItemsWrapper.h"
#include "imgui.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace {
struct Choice {
	const char* label;
	const char* value;
};

constexpr Choice kArenas[] = {
	{ "DFH Stadium", "Stadium_P" },
	{ "Urban Central", "Stadium_UrbanCentral_P" },
	{ "Mannfield", "Stadium_Mannfield_P" },
	{ "Beckwith Park", "Stadium_BeckwithPark_P" },
	{ "Wasteland", "Stadium_Wasteland_P" },
	{ "Utopia Coliseum", "Stadium_UtopiaStadium_P" },
	{ "Aquadome", "Stadium_Aquadome_P" },
	{ "Starbase ARC", "Stadium_StarbaseARC_P" },
	{ "Neo Tokyo", "Stadium_NeoTokyo_P" },
	{ "Cosmic", "Stadium_Cosmic_P" },
	{ "Salty Shores", "Stadium_SaltyShores_P" },
	{ "Farmstead", "Stadium_Farmstead_P" },
	{ "Forbidden Temple", "Stadium_Temple_P" },
	{ "Rivals Arena", "Stadium_Rivals_P" },
	{ "Mannfield (Snowy)", "Stadium_Mannfield_Snowy_P" },
};

constexpr Choice kModes[] = {
	{ "Soccar", "TAGame.GameInfo_Soccar_TA" },
	{ "Hoops", "TAGame.GameInfo_Basketball_TA" },
	{ "Snow Day", "TAGame.GameInfo_Hockey_TA" },
	{ "Rumble", "TAGame.GameInfo_Rumble_TA" },
	{ "Dropshot", "TAGame.GameInfo_Dropshot_TA" },
};

constexpr Choice kBotDifficulties[] = {
	{ "No bots", "" },
	{ "Rookie", "BotDifficulty_Rookie" },
	{ "Pro", "BotDifficulty_Pro" },
	{ "All-Star", "BotDifficulty_AllStar" },
};

constexpr Choice kPaints[] = {
	{ "None", "0" }, { "Crimson", "1" }, { "Lime", "2" }, { "Black", "3" },
	{ "Sky Blue", "4" }, { "Cobalt", "5" }, { "Burnt Sienna", "6" },
	{ "Forest Green", "7" }, { "Purple", "8" }, { "Pink", "9" },
	{ "Orange", "10" }, { "Grey", "11" }, { "Titanium White", "12" },
	{ "Saffron", "13" }, { "Gold", "14" }, { "Rose Gold", "15" },
	{ "White Gold", "16" }, { "Onyx", "17" }, { "Platinum", "18" },
};

constexpr int kBotLimit = 7;
constexpr int kLoadoutSlotCount = 27;

struct LoadoutSlot {
	const char* label;
	int index;
};

// Slots 7 and 12 are finish IDs in BotLoadoutData, rather than regular products.
// The other entries cover the cosmetic slots and omit crates, blueprints, and currency.
constexpr LoadoutSlot kLoadoutSlots[] = {
	{ "Body", 0 }, { "Decal", 1 }, { "Wheels", 2 }, { "Rocket Boost", 3 },
	{ "Antenna", 4 }, { "Topper", 5 }, { "Bumper", 6 }, { "Paint Finish", 7 },
	{ "Bot", 8 }, { "Logo", 9 }, { "Underglow", 10 }, { "Custom Finish", 12 },
	{ "Engine Audio", 13 }, { "Trail", 14 }, { "Goal Explosion", 15 },
	{ "Player Banner", 16 }, { "Goal Stinger", 18 }, { "Player Avatar", 19 },
	{ "Avatar Border", 20 }, { "Player Title", 21 }, { "Esports Team", 22 },
};

struct ItemChoice {
	int slot = -1;
	int id = 0;
	std::string name;
	bool paintable = false;
};

struct BotProfile {
	std::array<char, 32> name{};
	int team = 0; // 0 = auto, 1 = blue, 2 = orange
	std::array<int, kLoadoutSlotCount> products{};
	std::array<int, kLoadoutSlotCount> paints{};
	int customColor = 0;
	int teamColor = 0;
};

struct BotApplication {
	std::atomic<bool> cancelled{ false };
	std::atomic<int> appliedCount{ 0 };
	std::atomic<bool> timedOut{ false };
	std::vector<BotProfile> profiles;
	std::unordered_set<std::uintptr_t> appliedBots;
};

template <std::size_t N>
bool DrawChoice(const char* label, const Choice (&choices)[N], int& selected) {
	selected = std::clamp(selected, 0, static_cast<int>(N) - 1);
	bool changed = false;
	if (ImGui::BeginCombo(label, choices[selected].label)) {
		for (int i = 0; i < static_cast<int>(N); ++i) {
			const bool isSelected = selected == i;
			if (ImGui::Selectable(choices[i].label, isSelected)) {
				selected = i;
				changed = true;
			}
			if (isSelected)
				ImGui::SetItemDefaultFocus();
		}
		ImGui::EndCombo();
	}
	return changed;
}

bool IsValidHost(const std::string& host) {
	if (host.empty() || host.size() > 253)
		return false;

	const bool looksLikeIpv4 = std::all_of(host.begin(), host.end(), [](unsigned char c) {
		return std::isdigit(c) || c == '.';
	});
	if (looksLikeIpv4) {
		int partCount = 0;
		size_t start = 0;
		while (start < host.size()) {
			const size_t end = host.find('.', start);
			const size_t length = (end == std::string::npos ? host.size() : end) - start;
			if (length == 0 || length > 3)
				return false;
			int value = 0;
			for (size_t i = start; i < start + length; ++i)
				value = value * 10 + (host[i] - '0');
			if (value > 255)
				return false;
			++partCount;
			if (end == std::string::npos)
				break;
			start = end + 1;
		}
		return partCount == 4 && host.back() != '.';
	}

	// DNS hostnames are allowed, but URL separators, whitespace, and Unreal
	// console command characters are rejected before constructing the command.
	if (host.front() == '.' || host.back() == '.')
		return false;
	size_t labelStart = 0;
	while (labelStart < host.size()) {
		const size_t end = host.find('.', labelStart);
		const size_t labelEnd = end == std::string::npos ? host.size() : end;
		const size_t length = labelEnd - labelStart;
		if (length == 0 || length > 63 || host[labelStart] == '-' || host[labelEnd - 1] == '-')
			return false;
		for (size_t i = labelStart; i < labelEnd; ++i) {
			const unsigned char c = static_cast<unsigned char>(host[i]);
			if (!std::isalnum(c) && c != '-')
				return false;
		}
		if (end == std::string::npos)
			break;
		labelStart = end + 1;
	}
	return true;
}

std::string SafeDisplayName(const std::array<char, 32>& name) {
	std::string result;
	for (unsigned char c : name) {
		if (c == '\0')
			break;
		if (!std::iscntrl(c))
			result.push_back(static_cast<char>(c));
	}
	return result;
}
}

class RocketLeagueTASLAN final : public BakkesMod::Plugin::BakkesModPlugin,
	public BakkesMod::Plugin::PluginSettingsWindow {
public:
	void onLoad() override {
		for (int i = 0; i < kBotLimit; ++i) {
			const std::string defaultName = "TAS Bot " + std::to_string(i + 1);
			std::snprintf(bots_[i].name.data(), bots_[i].name.size(), "%s", defaultName.c_str());
		}
		if (gameWrapper)
			gameWrapper->Execute([this](GameWrapper*) { RefreshItemCatalog(); });
	}

	void onUnload() override {
		if (pendingBotApplication_)
			pendingBotApplication_->cancelled.store(true);
	}

	void RenderSettings() override {
		ImGui::TextUnformatted("Rocket League TAS LAN");
		ImGui::TextWrapped("Host a LAN match or join a friend's match. Friends outside your local network can connect using the host's VPN address.");
		ImGui::Separator();

		DrawChoice("Arena", kArenas, arenaIndex_);
		DrawChoice("Mode", kModes, modeIndex_);
		if (DrawChoice("Bot difficulty", kBotDifficulties, botDifficultyIndex_) && botDifficultyIndex_ == 0)
			botCount_ = 0;
		ImGui::TextDisabled("Difficulty is shared by all bots in the match.");

		constexpr int playerSlots[] = { 2, 4, 6, 8 };
		playerSlotsIndex_ = std::clamp(playerSlotsIndex_, 0, 3);
		const std::string selectedSlots = std::to_string(playerSlots[playerSlotsIndex_]);
		if (ImGui::BeginCombo("Player slots", selectedSlots.c_str())) {
			for (int i = 0; i < 4; ++i) {
				const std::string label = std::to_string(playerSlots[i]);
				const bool isSelected = playerSlotsIndex_ == i;
				if (ImGui::Selectable(label.c_str(), isSelected))
					playerSlotsIndex_ = i;
				if (isSelected)
					ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}

		const int maxBots = std::max(0, playerSlots[playerSlotsIndex_] - 1);
		botCount_ = std::clamp(botCount_, 0, maxBots);
		if (ImGui::SliderInt("Bot count", &botCount_, 0, maxBots) && botCount_ > 0 && botDifficultyIndex_ == 0)
			botDifficultyIndex_ = 1;
		if (botCount_ > 0 && botDifficultyIndex_ == 0)
			botDifficultyIndex_ = 1;

		if (ImGui::Button("Refresh item catalog") && gameWrapper)
			gameWrapper->Execute([this](GameWrapper*) { RefreshItemCatalog(); });
		ImGui::SameLine();
		ImGui::Text("%zu items", itemCatalog_.size());
		if (!catalogMessage_.empty())
			ImGui::TextDisabled("%s", catalogMessage_.c_str());

		ImGui::Separator();
		ImGui::TextUnformatted("Bot roster");
		ImGui::InputText("Search cosmetics", itemSearch_.data(), itemSearch_.size());
		const int editableBots = std::clamp(botCount_, 0, kBotLimit);
		for (int i = 0; i < editableBots; ++i)
			RenderBotProfile(i);

		if (ImGui::CollapsingHeader("Bot preview", ImGuiTreeNodeFlags_DefaultOpen))
			RenderBotPreview();
		if (pendingBotApplication_ && !pendingBotApplication_->profiles.empty()) {
			const int applied = pendingBotApplication_->appliedCount.load();
			const int total = static_cast<int>(pendingBotApplication_->profiles.size());
			if (pendingBotApplication_->cancelled.load() && applied < total)
				ImGui::Text("Bot customization stopped. This client is no longer hosting the match.");
			else if (pendingBotApplication_->timedOut.load())
				ImGui::TextWrapped("Sent settings to %d of %d bots. This cosmetic API is experimental; check the match and retry if a bot kept its default loadout.", applied, total);
			else if (applied >= total)
				ImGui::Text("Sent settings to %d bot(s).", total);
			else
				ImGui::Text("Waiting for bots... %d/%d found.", applied, total);
		}

		if (ImGui::Button("Host LAN match") && gameWrapper) {
			const std::string arena = kArenas[arenaIndex_].value;
			const std::string mode = kModes[modeIndex_].value;
			const std::string botDifficulty = kBotDifficulties[botDifficultyIndex_].value;
			const int slots = playerSlots[playerSlotsIndex_];
			const int count = std::clamp(botCount_, 0, std::min(kBotLimit, slots - 1));
			std::vector<BotProfile> profiles(bots_.begin(), bots_.begin() + count);
			gameWrapper->Execute([this, arena, mode, botDifficulty, slots, count, profiles](GameWrapper*) {
				HostMatch(arena, mode, botDifficulty, slots, count, profiles);
			});
		}

		ImGui::Separator();
		ImGui::TextUnformatted("Join a match");
		ImGui::InputText("Host IP / hostname", joinAddress_.data(), joinAddress_.size());
		ImGui::InputInt("Port", &joinPort_);
		joinPort_ = std::clamp(joinPort_, 1, 65535);
		if (ImGui::Button("Join LAN match") && gameWrapper) {
			const std::string address = joinAddress_.data();
			const int port = joinPort_;
			gameWrapper->Execute([this, address, port](GameWrapper*) {
				JoinMatch(address, port);
			});
		}
	}

	std::string GetPluginName() override { return "RocketLeagueTASLAN"; }

	void SetImGuiContext(uintptr_t context) override {
		ImGui::SetCurrentContext(reinterpret_cast<ImGuiContext*>(context));
	}

private:
	static bool MatchesSearch(const std::string& value, const char* search) {
		if (!search || !*search)
			return true;
		std::string haystack = value;
		std::string needle = search;
		std::transform(haystack.begin(), haystack.end(), haystack.begin(), [](unsigned char c) {
			return static_cast<char>(std::tolower(c));
		});
		std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) {
			return static_cast<char>(std::tolower(c));
		});
		return haystack.find(needle) != std::string::npos;
	}

	std::string ItemLabel(int slot, int productId) const {
		if (productId == 0)
			return "None";
		for (const auto& item : itemCatalog_)
			if (item.slot == slot && item.id == productId)
				return item.name;
		return "Unknown item (" + std::to_string(productId) + ")";
	}

	static const char* PaintLabel(int paintId) {
		if (paintId < 0 || paintId >= static_cast<int>(std::size(kPaints)))
			return "Unknown";
		return kPaints[paintId].label;
	}

	void RenderBotProfile(int botIndex) {
		BotProfile& bot = bots_[botIndex];
		const std::string header = std::string(bot.name.data()) + "##bot" + std::to_string(botIndex);
		if (!ImGui::CollapsingHeader(header.c_str()))
			return;

		ImGui::InputText(("Name##botname" + std::to_string(botIndex)).c_str(), bot.name.data(), bot.name.size());
		constexpr const char* teams[] = { "Auto", "Blue", "Orange" };
		bot.team = std::clamp(bot.team, 0, 2);
		const std::string teamId = "Team##botteam" + std::to_string(botIndex);
		if (ImGui::BeginCombo(teamId.c_str(), teams[bot.team])) {
			for (int team = 0; team < 3; ++team) {
				if (ImGui::Selectable(teams[team], bot.team == team))
					bot.team = team;
			}
			ImGui::EndCombo();
		}

		ImGui::TextUnformatted("Team and accent color palette IDs (advanced)");
		const std::string teamColorId = "Team color ID##teamcolor" + std::to_string(botIndex);
		const std::string customColorId = "Accent color ID##customcolor" + std::to_string(botIndex);
		ImGui::InputInt(teamColorId.c_str(), &bot.teamColor);
		ImGui::InputInt(customColorId.c_str(), &bot.customColor);
		bot.teamColor = std::clamp(bot.teamColor, 0, 255);
		bot.customColor = std::clamp(bot.customColor, 0, 255);

		for (const auto& slot : kLoadoutSlots)
			RenderLoadoutSlot(bot, botIndex, slot);
	}

	void RenderLoadoutSlot(BotProfile& bot, int botIndex, const LoadoutSlot& slot) {
		const std::string currentItem = ItemLabel(slot.index, bot.products[slot.index]);
		const std::string comboId = std::string(slot.label) + "##bot" + std::to_string(botIndex);
		if (ImGui::BeginCombo(comboId.c_str(), currentItem.c_str())) {
			if (ImGui::Selectable("None", bot.products[slot.index] == 0)) {
				bot.products[slot.index] = 0;
				bot.paints[slot.index] = 0;
			}
			for (const auto& item : itemCatalog_) {
				if (item.slot != slot.index || !MatchesSearch(item.name, itemSearch_.data()))
					continue;
				const std::string label = item.name + " (" + std::to_string(item.id) + ")";
				if (ImGui::Selectable(label.c_str(), bot.products[slot.index] == item.id)) {
					bot.products[slot.index] = item.id;
					if (!item.paintable)
						bot.paints[slot.index] = 0;
				}
			}
			ImGui::EndCombo();
		}

		const auto selected = std::find_if(itemCatalog_.begin(), itemCatalog_.end(), [&](const ItemChoice& item) {
			return item.slot == slot.index && item.id == bot.products[slot.index];
		});
		if (bot.products[slot.index] != 0 && selected != itemCatalog_.end() && selected->paintable && slot.index != 7 && slot.index != 12) {
			ImGui::SameLine();
			ImGui::SetNextItemWidth(130.0f);
			const std::string paintCombo = "Paint: " + std::string(PaintLabel(bot.paints[slot.index])) +
				"##paint" + std::to_string(botIndex) + "_" + std::to_string(slot.index);
			int paintId = std::clamp(bot.paints[slot.index], 0, static_cast<int>(std::size(kPaints)) - 1);
			if (DrawChoice(paintCombo.c_str(), kPaints, paintId))
				bot.paints[slot.index] = paintId;
		}
	}

	void RefreshItemCatalog() {
		if (!gameWrapper) {
			catalogMessage_ = itemCatalog_.empty() ? "Item catalog is not ready. Refresh from the main menu." : "Catalog refresh unavailable; keeping the previous item list.";
			return;
		}
		ItemsWrapper items = gameWrapper->GetItemsWrapper();
		if (items.IsNull()) {
			catalogMessage_ = itemCatalog_.empty() ? "Item catalog is not ready. Refresh from the main menu." : "Catalog is not ready; keeping the previous item list.";
			return;
		}
		auto products = items.GetAllProducts();
		std::vector<ItemChoice> refreshedCatalog;
		for (int i = 0; i < products.Count(); ++i) {
			ProductWrapper product = products.Get(i);
			if (product.IsNull() || !product.CanEquip())
				continue;
			ProductSlotWrapper slot = product.GetSlot();
			if (slot.IsNull())
				continue;
			const int slotIndex = slot.GetSlotIndex();
			const bool editableSlot = std::any_of(std::begin(kLoadoutSlots), std::end(kLoadoutSlots), [slotIndex](const LoadoutSlot& candidate) {
				return candidate.index == slotIndex;
			});
			const int productId = product.GetID();
			if (!editableSlot || slotIndex < 0 || slotIndex >= kLoadoutSlotCount || productId <= 0)
				continue;
			const std::string label = product.GetLabel().ToString();
			if (!label.empty())
				refreshedCatalog.push_back({ slotIndex, productId, label, product.IsPaintable() });
		}
		std::sort(refreshedCatalog.begin(), refreshedCatalog.end(), [](const ItemChoice& a, const ItemChoice& b) {
			if (a.slot != b.slot)
				return a.slot < b.slot;
			if (a.id != b.id)
				return a.id < b.id;
			return a.name < b.name;
		});
		refreshedCatalog.erase(std::unique(refreshedCatalog.begin(), refreshedCatalog.end(), [](const ItemChoice& a, const ItemChoice& b) {
			return a.slot == b.slot && a.id == b.id;
		}), refreshedCatalog.end());
		std::sort(refreshedCatalog.begin(), refreshedCatalog.end(), [](const ItemChoice& a, const ItemChoice& b) {
			if (a.slot != b.slot)
				return a.slot < b.slot;
			return a.name < b.name;
		});
		if (refreshedCatalog.empty()) {
			catalogMessage_ = itemCatalog_.empty() ? "No equipable cosmetics found. Refresh from the main menu." : "Refresh returned no items; keeping the previous catalog.";
			return;
		}
		itemCatalog_ = std::move(refreshedCatalog);
		catalogMessage_.clear();
	}

	void RenderBotPreview() {
		if (botCount_ <= 0) {
			ImGui::TextUnformatted("No bots selected.");
			return;
		}
		previewBotIndex_ = std::clamp(previewBotIndex_, 0, botCount_ - 1);
		if (botCount_ > 1)
			ImGui::SliderInt("Preview bot", &previewBotIndex_, 0, botCount_ - 1);
		const BotProfile& bot = bots_[previewBotIndex_];

		ImGui::BeginChild("BotPreviewCard", ImVec2(0, 320), true);
		ImGui::Text("%s", bot.name.data());
		ImGui::Text("%s | %s", bot.team == 1 ? "Blue" : bot.team == 2 ? "Orange" : "Auto team",
			kBotDifficulties[botDifficultyIndex_].label);

		const ImVec2 canvas = ImGui::GetCursorScreenPos();
		const ImVec2 carOrigin(canvas.x + 12.0f, canvas.y + 12.0f);
		const ImU32 carColor = bot.team == 1 ? IM_COL32(48, 115, 230, 255) :
			bot.team == 2 ? IM_COL32(230, 119, 42, 255) : IM_COL32(115, 125, 140, 255);
		ImDrawList* draw = ImGui::GetWindowDrawList();
		draw->AddRectFilled(ImVec2(carOrigin.x + 15, carOrigin.y + 11), ImVec2(carOrigin.x + 35, carOrigin.y + 27), IM_COL32(28, 31, 38, 255), 3.0f);
		draw->AddRectFilled(ImVec2(carOrigin.x + 15, carOrigin.y + 61), ImVec2(carOrigin.x + 35, carOrigin.y + 77), IM_COL32(28, 31, 38, 255), 3.0f);
		draw->AddRectFilled(ImVec2(carOrigin.x + 93, carOrigin.y + 11), ImVec2(carOrigin.x + 113, carOrigin.y + 27), IM_COL32(28, 31, 38, 255), 3.0f);
		draw->AddRectFilled(ImVec2(carOrigin.x + 93, carOrigin.y + 61), ImVec2(carOrigin.x + 113, carOrigin.y + 77), IM_COL32(28, 31, 38, 255), 3.0f);
		draw->AddRectFilled(ImVec2(carOrigin.x + 9, carOrigin.y + 22), ImVec2(carOrigin.x + 119, carOrigin.y + 66), carColor, 14.0f);
		draw->AddRectFilled(ImVec2(carOrigin.x + 39, carOrigin.y + 27), ImVec2(carOrigin.x + 89, carOrigin.y + 61), IM_COL32(36, 43, 56, 255), 9.0f);
		draw->AddRectFilled(ImVec2(carOrigin.x + 57, carOrigin.y + 24), ImVec2(carOrigin.x + 70, carOrigin.y + 64), IM_COL32(236, 239, 243, 220), 3.0f);
		draw->AddTriangleFilled(ImVec2(carOrigin.x + 64, carOrigin.y + 2), ImVec2(carOrigin.x + 50, carOrigin.y + 23), ImVec2(carOrigin.x + 78, carOrigin.y + 23), carColor);
		ImGui::Dummy(ImVec2(134.0f, 88.0f));
		ImGui::SameLine();
		ImGui::BeginGroup();
		ImGui::Text("Body: %s", ItemLabel(0, bot.products[0]).c_str());
		ImGui::Text("Decal: %s", ItemLabel(1, bot.products[1]).c_str());
		ImGui::Text("Wheels: %s", ItemLabel(2, bot.products[2]).c_str());
		ImGui::Text("Boost: %s", ItemLabel(3, bot.products[3]).c_str());
		ImGui::Text("Trail: %s", ItemLabel(14, bot.products[14]).c_str());
		ImGui::Text("Goal explosion: %s", ItemLabel(15, bot.products[15]).c_str());
		ImGui::Text("Banner: %s", ItemLabel(16, bot.products[16]).c_str());
		ImGui::EndGroup();
		ImGui::Text("Color IDs: team %d, accent %d", bot.teamColor, bot.customColor);
		ImGui::TextWrapped("2D loadout mockup. The car silhouette shows the selected team color; item names are exact, while this SDK does not expose a standalone 3D bot preview in this plugin window.");
		ImGui::EndChild();
	}

	static void ScheduleBotApplication(GameWrapper* wrapper, const std::shared_ptr<BotApplication>& application, int retriesLeft) {
		if (!wrapper || !application || application->cancelled.load())
			return;
		wrapper->SetTimeout([application, retriesLeft](GameWrapper* callbackWrapper) {
			ApplyBotProfiles(callbackWrapper, application, retriesLeft);
		}, 0.75f);
	}

	static void ApplyBotProfiles(GameWrapper* wrapper, const std::shared_ptr<BotApplication>& application, int retriesLeft) {
		if (!wrapper || !application || application->cancelled.load() || application->profiles.empty())
			return;
		bool retry = !wrapper->IsInGame();
		if (!retry) {
			ServerWrapper server = wrapper->GetGameEventAsServer();
			if (!server.memory_address) {
				retry = true;
			} else if (!server.HasAuthority()) {
				application->timedOut.store(true);
				application->cancelled.store(true);
				return;
			} else {
				auto pris = server.GetPRIs();
				int profileIndex = 0;
				for (int i = 0; i < pris.Count() && profileIndex < static_cast<int>(application->profiles.size()); ++i) {
					PriWrapper pri = pris.Get(i);
					if (!pri.memory_address || !pri.GetbBot())
						continue;
					if (application->appliedBots.count(pri.memory_address)) {
						++profileIndex;
						continue;
					}
					const BotProfile& profile = application->profiles[profileIndex];
					if (profile.team > 0)
						pri.ServerChangeTeam(profile.team - 1);

					BotLoadoutData loadout;
					loadout.team_color_id = static_cast<unsigned char>(profile.teamColor);
					loadout.custom_color_id = static_cast<unsigned char>(profile.customColor);
					bool hasCosmeticSelection = false;
					for (int slot = 0; slot < kLoadoutSlotCount; ++slot) {
						const int productId = profile.products[slot];
						if (productId <= 0)
							continue;
						if (slot == 7) {
							loadout.team_finish_id = productId;
							hasCosmeticSelection = true;
							continue;
						}
						if (slot == 12) {
							loadout.custom_finish_id = productId;
							hasCosmeticSelection = true;
							continue;
						}
						loadout.products[slot] = productId;
						hasCosmeticSelection = true;
						if (profile.paints[slot] > 0)
							loadout.product_attributes[productId].push_back({
								BotLoadoutData::Attribute::Type::PAINT, profile.paints[slot] });
					}

					if (hasCosmeticSelection || profile.teamColor != 0 || profile.customColor != 0)
						wrapper->SetBotLoadout(pri, loadout);
					const std::string name = SafeDisplayName(profile.name);
					if (!name.empty()) {
						pri.eventSetPlayerName(name);
						pri.ChangeNameForScoreboardAndNameplateInReplay(name);
					}
					application->appliedBots.insert(pri.memory_address);
					application->appliedCount.fetch_add(1);
					++profileIndex;
				}
				retry = profileIndex < static_cast<int>(application->profiles.size());
			}
		}
		if (retry && retriesLeft > 0)
			ScheduleBotApplication(wrapper, application, retriesLeft - 1);
		else if (retry)
			application->timedOut.store(true);
	}

	void HostMatch(const std::string& arena, const std::string& mode,
		const std::string& botDifficulty, int slots, int botCount,
		const std::vector<BotProfile>& profiles) {
		if (gameWrapper->IsInGame()) {
			Log("Leave the current match before hosting a new LAN match.");
			return;
		}
		if (botCount > slots - 1 || botCount > kBotLimit) {
			Log("Bot count must leave at least one player slot for the host.");
			return;
		}
		if (botCount > 0 && botDifficulty.empty()) {
			Log("Choose Rookie, Pro, or All-Star to host with bots.");
			return;
		}

		std::string tags;
		if (!botDifficulty.empty())
			tags = botDifficulty + ",";
		tags += "PlayerCount" + std::to_string(slots);
		const int connections = std::max(10, slots);
		std::string command = "open " + arena + "?Playtest?game=" + mode +
			"?GameTags=" + tags + "?NumPublicConnections=" + std::to_string(connections) +
			"?NumOpenPublicConnections=" + std::to_string(connections);
		if (botCount > 0)
			command += "?NumBots=" + std::to_string(botCount);
		command += "?Lan?Listen";

		if (pendingBotApplication_)
			pendingBotApplication_->cancelled.store(true);
		auto application = std::make_shared<BotApplication>();
		application->profiles = profiles;
		pendingBotApplication_ = application;
		gameWrapper->SetTimeout([command, application](GameWrapper* wrapper) {
			if (application->cancelled.load())
				return;
			wrapper->ExecuteUnrealCommand(command);
			ScheduleBotApplication(wrapper, application, 20);
		}, 0.1f);
		Log("Starting LAN match on " + arena + ". Friends can join with your LAN or VPN IP.");
	}

	void JoinMatch(const std::string& address, int port) {
		if (gameWrapper->IsInGame()) {
			Log("Leave the current match before joining another one.");
			return;
		}
		if (!IsValidHost(address)) {
			Log("Enter a valid IPv4 address or hostname. Do not include a port or path.");
			return;
		}
		if (pendingBotApplication_) {
			pendingBotApplication_->cancelled.store(true);
		}
		const int safePort = std::clamp(port, 1, 65535);
		const std::string command = "start " + address + ":" + std::to_string(safePort) + "/?Lan";
		gameWrapper->ExecuteUnrealCommand(command);
		Log("Joining LAN match at " + address + ":" + std::to_string(safePort) + ".");
	}

	void Log(const std::string& message) {
		if (cvarManager)
			cvarManager->log("RocketLeagueTASLAN: " + message);
	}

	int arenaIndex_ = 0;
	int modeIndex_ = 0;
	int botDifficultyIndex_ = 1;
	int playerSlotsIndex_ = 1;
	int botCount_ = 1;
	int previewBotIndex_ = 0;
	std::array<BotProfile, kBotLimit> bots_{};
	std::shared_ptr<BotApplication> pendingBotApplication_;
	std::vector<ItemChoice> itemCatalog_;
	std::array<char, 64> itemSearch_{};
	std::string catalogMessage_;
	std::array<char, 64> joinAddress_{ '1', '2', '7', '.', '0', '.', '0', '.', '1' };
	int joinPort_ = 7777;
};

BAKKESMOD_PLUGIN(RocketLeagueTASLAN, "Rocket League TAS LAN", "0.2.0", PLUGINTYPE_FREEPLAY)
