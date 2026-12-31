#include "Settings.h"
#include "Ini.h"
#include "SkyrimNet.h"

#include <algorithm>
#include <charconv>

namespace RumourEngine::Settings {

    namespace {

        // Those that aren't at their defaults, as Refresh reads them, for the log.
        thread_local std::string* t_changed = nullptr;
        std::mutex                g_changedLock;
        std::string               g_changed;
        bool                      g_changedLogged = false;

        void NoteChanged(const char* path, const std::string& value, const std::string& fallback) {
            if (!t_changed || value == fallback) return;
            *t_changed += fmt::format("{}{} = {} ({})", t_changed->empty() ? "" : "; ", path, value.empty() ? "nothing" : value,
                                      fallback.empty() ? "nothing" : fallback);
        }

        std::string ReadString(const char* path, const char* fallback) {
            auto v = SkyrimNet::Setting(path, fallback);
            NoteChanged(path, v, fallback);
            return v;
        }

        bool ReadBool(const char* path, bool fallback) {
            auto v = SkyrimNet::Setting(path, fallback ? "true" : "false");
            const bool out = v == "true" || v == "1" ? true : v == "false" || v == "0" ? false : fallback;
            NoteChanged(path, out ? "on" : "off", fallback ? "on" : "off");
            return out;
        }

        int ReadInt(const char* path, int fallback) {
            auto v = SkyrimNet::Setting(path, std::to_string(fallback).c_str());
            int  out = fallback;
            auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
            if (ec != std::errc{}) out = fallback;
            NoteChanged(path, std::to_string(out), std::to_string(fallback));
            return out;
        }

        double ReadDouble(const char* path, double fallback) {
            auto   v = SkyrimNet::Setting(path, std::to_string(fallback).c_str());
            double out = fallback;
            auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
            if (ec != std::errc{}) out = fallback;
            NoteChanged(path, fmt::format("{:g}", out), fmt::format("{:g}", fallback));
            return out;
        }

        TellWhere ReadTellWhere(const char* path) {
            auto v = ReadString(path, "taverns");
            for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (v == "never") return TellWhere::Never;
            if (v == "towns") return TellWhere::Towns;
            if (v == "anywhere") return TellWhere::Anywhere;
            return TellWhere::Taverns;
        }

        std::mutex                                      g_namesLock;
        std::string                                     g_namesText;  // as set, to parse it only when it changes
        std::shared_ptr<const std::vector<std::string>> g_names = std::make_shared<const std::vector<std::string>>();

        /** "Raven, the Grey Wolf" as a list. */
        void ReadPlayerNames() {
            const auto      text = ReadString("general.player_names", "");
            std::lock_guard lk(g_namesLock);
            if (text == g_namesText) return;
            g_namesText = text;
            std::vector<std::string> out;
            std::string_view         rest = text;
            while (!rest.empty()) {
                const auto comma = rest.find(',');
                auto       name = Ini::Trim(rest.substr(0, comma));
                if (!name.empty()) out.push_back(std::move(name));
                rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
            }
            logger::info("Settings: the player has {} other name(s)", out.size());
            g_names = std::make_shared<const std::vector<std::string>>(std::move(out));
        }

        std::atomic<bool>      g_enabled = true;
        std::atomic<int>       g_millFloor = 4;
        std::atomic<bool>      g_dumpMills = true;
        std::atomic<bool>      g_logPrompts = false;
        std::atomic<int>       g_maxRumours = 3;
        std::atomic<int>       g_airingsUntilStale = 3;
        std::atomic<bool>      g_starterEnabled = true;
        std::atomic<int>       g_starterCooldown = 180;
        std::atomic<int>       g_itemCooldown = 15;
        std::atomic<int>       g_tellerCooldown = 5;
        std::atomic<double>    g_speakingSeconds = 15.0;
        std::atomic<double>    g_quietSeconds = 30.0;
        std::atomic<double>    g_playerQuietSeconds = 60.0;
        std::atomic<double>    g_minTeller = 0.6;
        std::atomic<double>    g_askSubject = 0.7;
        std::atomic<double>    g_sameTable = 0.9;
        std::atomic<double>    g_oldTalkChance = 0.1;
        std::atomic<double>    g_oldTalkHours = 48.0;
        std::atomic<double>    g_subjectShare = 0.75;
        std::atomic<bool>      g_rateBios = true;
        std::atomic<double>    g_bioWeight = 0.7;
        std::atomic<bool>      g_reachEnabled = true;
        std::atomic<double>    g_reachBaseRate = 0.5;
        std::atomic<double>    g_reachGossipRate = 2.0;
        std::atomic<TellWhere> g_tellPlayer = TellWhere::Taverns;
        std::atomic<TellWhere> g_tellParty = TellWhere::Taverns;
        std::atomic<double>    g_hopTickHours = 2.0;
        std::atomic<double>    g_hopDecayLocal = 0.9;
        std::atomic<double>    g_hopDecayTravel = 0.6;
        std::atomic<double>    g_decayTravelPerN = 0.3;
        std::atomic<double>    g_travelRateScale = 8.0;
        std::atomic<double>    g_travelExponent = 4.0;
        std::atomic<double>    g_notabilityFloor = 0.15;
        std::atomic<double>    g_baseFreshDays = 2.0;
        std::atomic<double>    g_freshPerNotability = 6.0;
        std::atomic<int>       g_maxMills = 80;
        std::atomic<bool>      g_retellEager = false;
        std::atomic<bool>      g_harvestEnabled = true;
        std::atomic<double>    g_harvestInterval = 2.0;
        std::atomic<double>    g_harvestWindow = 2.0;
        std::atomic<double>    g_importanceFloor = 0.5;
        std::atomic<double>    g_gossipFloorBonus = 0.2;
        std::atomic<double>    g_screenThreshold = 0.6;
        std::atomic<double>    g_gossipThresholdBonus = 0.25;
        std::atomic<int>       g_minInterest = 3;
        std::atomic<int>       g_harvestMaxActors = 10;
        std::atomic<int>       g_harvestPerActor = 6;
        std::atomic<bool>      g_rememberTelling = true;
        std::atomic<bool>      g_skipDead = true;
        std::atomic<double>    g_harvestDelay = 6.0;
        std::atomic<double>    g_sameHappeningHours = 0.5;
        std::atomic<int>       g_maxSeeds = 6;
        std::atomic<double>    g_settleHours = 24.0;
        std::atomic<double>    g_settleMaxDays = 3.0;
        std::atomic<int>       g_followerHarvestMax = 6;
        std::atomic<bool>      g_promoteEnabled = true;
        std::atomic<double>    g_promoteNotability = 0.8;
        std::atomic<double>    g_promoteMinReach = 0.25;
        std::atomic<double>    g_promoteLasting = 0.35;
        std::atomic<double>    g_promoteLocalLasting = 0.3;
        std::atomic<bool>      g_questsEnabled = true;
        std::atomic<double>    g_questsHeard = 0.5;
        std::atomic<double>    g_questsNotability = 0.7;
        std::atomic<bool>      g_questsOldNews = false;
        std::atomic<double>    g_questsOldNewsFar = 0.5;
        std::atomic<int>       g_questsOldNewsMax = 5;
        std::atomic<int>       g_questsOldNewsLocalMax = 10;
    }

    void Refresh() {
        std::string changed;
        t_changed = &changed;
        g_enabled = ReadBool("general.enabled", true);
        ReadPlayerNames();
        g_millFloor = ReadInt("mills.floor", 4);
        g_dumpMills = ReadBool("debug.dump_mills", true);
        g_logPrompts = ReadBool("debug.log_prompts", false);
        g_maxRumours = ReadInt("delivery.max_rumours_per_prompt", 3);
        g_airingsUntilStale = ReadInt("delivery.airings_until_stale", 3);
        g_starterEnabled = ReadBool("starter.enabled", true);
        g_starterCooldown = ReadInt("starter.cooldown_seconds", 180);
        g_itemCooldown = ReadInt("starter.item_cooldown_minutes", 15);
        g_tellerCooldown = std::clamp(ReadInt("starter.teller_cooldown_minutes", 5), 0, 240);
        g_speakingSeconds = std::clamp(ReadDouble("starter.speaking_seconds", 15.0), 0.0, 120.0);
        g_quietSeconds = std::clamp(ReadDouble("starter.quiet_seconds", 30.0), 0.0, 300.0);
        g_playerQuietSeconds = std::clamp(ReadDouble("starter.player_quiet_seconds", 60.0), 0.0, 600.0);
        g_minTeller = ReadDouble("starter.min_teller_score", 0.6);
        g_askSubject = std::clamp(ReadDouble("starter.ask_subject_score", 0.7), 0.0, 1.0);
        g_sameTable = std::clamp(ReadDouble("starter.same_table_score", 0.9), 0.0, 1.0);
        g_oldTalkChance = std::clamp(ReadDouble("starter.old_talk_chance", 0.1), 0.0, 1.0);
        g_oldTalkHours = std::clamp(ReadDouble("starter.old_talk_hours", 48.0), 1.0, 720.0);
        g_subjectShare = std::clamp(ReadDouble("reach.subject_share", 0.75), 0.0, 1.0);
        g_rateBios = ReadBool("gossip.rate_bios", true);
        g_bioWeight = std::clamp(ReadDouble("gossip.bio_weight", 0.7), 0.0, 1.0);
        g_reachEnabled = ReadBool("reach.enabled", true);
        g_reachBaseRate = std::clamp(ReadDouble("reach.base_rate", 0.5), 0.0, 100.0);
        g_reachGossipRate = std::clamp(ReadDouble("reach.gossip_rate", 2.0), 0.0, 100.0);
        g_tellPlayer = ReadTellWhere("starter.tell_player");
        g_tellParty = ReadTellWhere("starter.tell_party");
        g_hopTickHours = std::clamp(ReadDouble("spread.tick_hours", 2.0), 0.25, 24.0);
        g_hopDecayLocal = std::clamp(ReadDouble("spread.decay_local", 0.9), 0.0, 1.0);
        g_hopDecayTravel = std::clamp(ReadDouble("spread.decay_travel", 0.6), 0.0, 1.0);
        g_decayTravelPerN = std::clamp(ReadDouble("spread.decay_travel_per_notability", 0.3), 0.0, 1.0);
        g_travelRateScale = std::clamp(ReadDouble("spread.travel_rate_scale", 8.0), 0.0, 100.0);
        g_travelExponent = std::clamp(ReadDouble("spread.travel_exponent", 4.0), 0.5, 8.0);
        g_notabilityFloor = std::clamp(ReadDouble("spread.notability_floor", 0.15), 0.0, 1.0);
        g_baseFreshDays = std::max(0.1, ReadDouble("spread.base_fresh_days", 2.0));
        g_freshPerNotability = std::max(0.0, ReadDouble("spread.fresh_days_per_notability", 6.0));
        g_maxMills = std::max(1, ReadInt("spread.max_mills_per_rumour", 80));
        auto mode = ReadString("retell.mode", "lazy");
        g_retellEager = mode == "eager";
        g_harvestEnabled = ReadBool("harvest.enabled", true);
        g_harvestInterval = std::clamp(ReadDouble("harvest.interval_hours", 2.0), 0.25, 48.0);
        g_harvestWindow = std::clamp(ReadDouble("harvest.window_days", 2.0), 0.25, 30.0);
        g_importanceFloor = std::clamp(ReadDouble("harvest.importance_floor", 0.5), 0.0, 1.0);
        g_gossipFloorBonus = std::clamp(ReadDouble("harvest.gossip_floor_bonus", 0.2), 0.0, 1.0);
        g_screenThreshold = std::clamp(ReadDouble("harvest.screen_threshold", 0.6), 0.0, 1.0);
        g_gossipThresholdBonus = std::clamp(ReadDouble("harvest.gossip_threshold_bonus", 0.25), 0.0, 1.0);
        g_minInterest = std::clamp(ReadInt("harvest.min_interest", 3), 1, 5);
        g_harvestMaxActors = std::clamp(ReadInt("harvest.max_actors", 10), 1, 50);
        g_harvestPerActor = std::clamp(ReadInt("harvest.memories_per_actor", 6), 1, 10);
        g_maxSeeds = std::clamp(ReadInt("harvest.max_seeds_per_sweep", 6), 1, 20);
        g_rememberTelling = ReadBool("harvest.remember_telling", true);
        g_skipDead = ReadBool("harvest.skip_dead", true);
        g_harvestDelay = std::clamp(ReadDouble("harvest.delay_hours", 6.0), 0.0, 48.0);
        g_sameHappeningHours = std::clamp(ReadDouble("harvest.same_happening_hours", 0.5), 0.0, 6.0);
        g_settleHours = std::clamp(ReadDouble("settle.hours", 24.0), 1.0, 240.0);
        g_settleMaxDays = std::clamp(ReadDouble("settle.max_days", 3.0), 0.25, 30.0);
        g_followerHarvestMax = std::clamp(ReadInt("settle.follower_harvest_max", 6), 0, 20);
        g_promoteEnabled = ReadBool("promote.enabled", true);
        g_promoteNotability = std::clamp(ReadDouble("promote.notability", 0.8), 0.0, 1.0);
        g_promoteMinReach = std::clamp(ReadDouble("promote.min_reach", 0.25), 0.0, 1.0);
        g_promoteLasting = std::clamp(ReadDouble("promote.lasting", 0.35), 0.0, 1.0);
        g_promoteLocalLasting = std::clamp(ReadDouble("promote.local_lasting", 0.3), 0.0, 1.0);
        g_questsEnabled = ReadBool("quests.enabled", true);
        g_questsHeard = std::clamp(ReadDouble("quests.heard", 0.5), 0.0, 1.0);
        g_questsNotability = std::clamp(ReadDouble("quests.notability", 0.7), 0.0, 1.0);
        g_questsOldNews = ReadBool("quests.old_news", false);
        g_questsOldNewsFar = std::clamp(ReadDouble("quests.old_news_far", 0.5), 0.0, 1.0);
        g_questsOldNewsMax = std::clamp(ReadInt("quests.old_news_max", 5), 0, 50);
        g_questsOldNewsLocalMax = std::clamp(ReadInt("quests.old_news_local_max", 10), 0, 50);
        t_changed = nullptr;
        // Without SkyrimNet every one reads as its default, which says nothing.
        std::lock_guard lk(g_changedLock);
        if (!SkyrimNet::Version() || (g_changedLogged && changed == g_changed)) return;
        g_changedLogged = true;
        g_changed = changed;
        if (changed.empty()) logger::info("Settings: all at their defaults");
        else logger::info("Settings: changed, with the default in brackets: {}", changed);
    }

    bool      Enabled() { return g_enabled; }
    int       MillFloor() { return g_millFloor; }
    bool      DumpMills() { return g_dumpMills; }
    bool      LogPrompts() { return g_logPrompts; }
    int       MaxRumoursPerPrompt() { return g_maxRumours; }
    int       AiringsUntilStale() { return g_airingsUntilStale; }
    bool      StarterEnabled() { return g_starterEnabled; }
    int       StarterCooldownSeconds() { return g_starterCooldown; }
    int       ItemCooldownMinutes() { return g_itemCooldown; }
    std::shared_ptr<const std::vector<std::string>> PlayerNames() {
        std::lock_guard lk(g_namesLock);
        return g_names;
    }
    int       TellerCooldownMinutes() { return g_tellerCooldown; }
    double    StarterSpeakingSeconds() { return g_speakingSeconds; }
    double    StarterQuietSeconds() { return g_quietSeconds; }
    double    StarterPlayerQuietSeconds() { return g_playerQuietSeconds; }
    double    MinTellerScore() { return g_minTeller; }
    double    AskSubjectScore() { return g_askSubject; }
    double    SameTableScore() { return g_sameTable; }
    double    OldTalkChance() { return g_oldTalkChance; }
    double    OldTalkHours() { return g_oldTalkHours; }
    double    ReachSubjectShare() { return g_subjectShare; }
    bool      RateBios() { return g_rateBios; }
    double    BioWeight() { return g_bioWeight; }
    bool      ReachEnabled() { return g_reachEnabled; }
    double    ReachBaseRate() { return g_reachBaseRate; }
    double    ReachGossipRate() { return g_reachGossipRate; }
    TellWhere TellPlayer() { return g_tellPlayer; }
    TellWhere TellParty() { return g_tellParty; }
    double    HopTickHours() { return g_hopTickHours; }
    double    HopDecayLocal() { return g_hopDecayLocal; }
    double    HopDecayTravel() { return g_hopDecayTravel; }
    double    DecayTravelPerNotability() { return g_decayTravelPerN; }
    double    TravelRateScale() { return g_travelRateScale; }
    double    TravelExponent() { return g_travelExponent; }
    double    NotabilityFloor() { return g_notabilityFloor; }
    double    BaseFreshDays() { return g_baseFreshDays; }
    double    FreshDaysPerNotability() { return g_freshPerNotability; }
    int       MaxMillsPerRumour() { return g_maxMills; }
    bool      RetellEager() { return g_retellEager; }
    bool      HarvestEnabled() { return g_harvestEnabled; }
    double    HarvestIntervalHours() { return g_harvestInterval; }
    double    HarvestWindowDays() { return g_harvestWindow; }
    double    ImportanceFloor() { return g_importanceFloor; }
    double    GossipFloorBonus() { return g_gossipFloorBonus; }
    double    ScreenThreshold() { return g_screenThreshold; }
    double    GossipThresholdBonus() { return g_gossipThresholdBonus; }
    int       MinInterest() { return g_minInterest; }
    int       HarvestMaxActors() { return g_harvestMaxActors; }
    int       HarvestMemoriesPerActor() { return g_harvestPerActor; }
    bool      RememberTelling() { return g_rememberTelling; }
    bool      HarvestSkipDead() { return g_skipDead; }
    double    HarvestDelayHours() { return g_harvestDelay; }
    double    SameHappeningHours() { return g_sameHappeningHours; }
    int       MaxSeedsPerSweep() { return g_maxSeeds; }
    double    SettleHours() { return g_settleHours; }
    double    SettleMaxDays() { return g_settleMaxDays; }
    int       FollowerHarvestMax() { return g_followerHarvestMax; }
    bool      PromoteEnabled() { return g_promoteEnabled; }
    double    PromoteNotability() { return g_promoteNotability; }
    double    PromoteMinReach() { return g_promoteMinReach; }
    double    PromoteLasting() { return g_promoteLasting; }
    double    PromoteLocalLasting() { return g_promoteLocalLasting; }
    bool      QuestsEnabled() { return g_questsEnabled; }
    double    QuestsHeard() { return g_questsHeard; }
    double    QuestsNotability() { return g_questsNotability; }
    bool      QuestsOldNews() { return g_questsOldNews; }
    double    QuestsOldNewsFar() { return g_questsOldNewsFar; }
    int       QuestsOldNewsMax() { return g_questsOldNewsMax; }
    int       QuestsOldNewsLocalMax() { return g_questsOldNewsLocalMax; }
}
