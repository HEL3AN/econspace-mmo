#include "sim/WorldRules.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <map>

namespace
{
WorldRules::Tide        g_tide;
WorldRules::Mouths      g_mouths;
WorldRules::Archive     g_archive;
WorldRules::Expeditions g_expeditions;
WorldRules::Growth      g_growth;
WorldRules::Convoys     g_convoys;
WorldRules::Jobs        g_jobs;
WorldRules::Contracts   g_contracts;
WorldRules::Holes       g_holes;
WorldRules::Scan        g_scan;
WorldRules::Ore         g_ore;
WorldRules::Fields      g_fields;
WorldRules::Events      g_events;
WorldRules::News        g_news;
WorldRules::Law         g_law;
WorldRules::Influence   g_influence;
WorldRules::Licences    g_licences;
WorldRules::Hangars     g_hangars;
WorldRules::Offices     g_offices;
WorldRules::Exchange    g_exchange;
WorldRules::Wrecks      g_wrecks;
WorldRules::Deliveries  g_deliveries;
WorldRules::Security    g_security;
WorldRules::Patrols     g_patrols;
WorldRules::Charts      g_charts;
WorldRules::Styles      g_styles;
std::string             g_error;

// Reads one section's values into their places: every field known, every number zero or
// more. False with `error` saying which field, and what is wrong with it.
bool ReadSection(const nlohmann::json& j, const std::string& where,
                 const std::map<std::string, double*>& numbers,
                 const std::map<std::string, int*>&    counts,
                 const std::map<std::string, bool*>& flags, std::string& error)
{
    if (!j.is_object())
    {
        error = where + ": not an object";
        return false;
    }
    for (auto it = j.begin(); it != j.end(); ++it)
    {
        const auto n = numbers.find(it.key());
        const auto c = counts.find(it.key());
        const auto f = flags.find(it.key());
        if (n != numbers.end() && it.value().is_number() && it.value().get<double>() >= 0.0)
            *n->second = it.value().get<double>();
        else if (c != counts.end() && it.value().is_number_integer() && it.value().get<int>() >= 0)
            *c->second = it.value().get<int>();
        else if (f != flags.end() && it.value().is_boolean())
            *f->second = it.value().get<bool>();
        else
        {
            const bool known = n != numbers.end() || c != counts.end() || f != flags.end();
            error = where + ": " +
                    (!known             ? "unknown field '" + it.key() + "'"
                     : f != flags.end() ? "'" + it.key() + "' is not true or false"
                                        : "'" + it.key() + "' is not a number of zero or more");
            return false;
        }
    }
    return true;
}
}  // namespace

namespace WorldRules
{

bool Load(const std::string& path)
{
    using nlohmann::json;
    g_error.clear();
    std::ifstream in(path);
    if (!in.is_open())
    {
        g_error = "cannot open " + path;
        return false;
    }
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("tide") || !j["tide"].is_object())
    {
        g_error = path + ": not a world rules file (no 'tide' object)";
        return false;
    }
    for (auto it = j.begin(); it != j.end(); ++it)
        if (it.key() != "schema" && it.key() != "tide" && it.key() != "mouths" &&
            it.key() != "archive" && it.key() != "expeditions" && it.key() != "growth" &&
            it.key() != "convoys" && it.key() != "jobs" && it.key() != "holes" &&
            it.key() != "scan" && it.key() != "contracts" && it.key() != "law" &&
            it.key() != "influence" && it.key() != "licences" && it.key() != "security" &&
            it.key() != "patrols" && it.key() != "charts" && it.key() != "styles" &&
            it.key() != "hangars" && it.key() != "offices" && it.key() != "exchange" &&
            it.key() != "deliveries" && it.key() != "wrecks" && it.key() != "ore" &&
            it.key() != "fields" && it.key() != "events" && it.key() != "news")
        {
            g_error = path + ": unknown field '" + it.key() + "'";
            return false;
        }

    Tide                                 t;
    const std::map<std::string, double*> numbers = {
        { "period", &t.period },
        { "threshold", &t.threshold },
        { "base", &t.base },
        { "perPlayer", &t.perPlayer },
        { "perExplore", &t.perExplore },
        { "exploreKnee", &t.exploreKnee },
        { "exploreCurve", &t.exploreCurve },
        { "surveyedWeight", &t.surveyedWeight },
        { "perSurvey", &t.perSurvey },
        { "minGapHours", &t.minGapHours },
        { "mouthHours", &t.mouthHours },
    };
    const std::map<std::string, int*> counts = { { "playerCap", &t.playerCap },
                                                 { "playersPerMouth", &t.playersPerMouth } };
    if (!ReadSection(j["tide"], path + ": tide", numbers, counts, {}, g_error))
        return false;
    // A zero here would be a world that opens a region every period, or never steps.
    if (t.period <= 0.0 || t.threshold <= 0.0 || t.exploreKnee <= 0.0 || t.playersPerMouth <= 0)
    {
        g_error = path + ": tide: period, threshold, exploreKnee and playersPerMouth must be more "
                         "than zero";
        return false;
    }

    // The sections S3 did not have may be left out: their defaults are the design's.
    Mouths m;
    if (j.contains("mouths") &&
        !ReadSection(j["mouths"], path + ": mouths",
                     { { "maxMass", &m.maxMass }, { "warnHours", &m.warnHours } }, {},
                     { { "anchors", &m.anchors } }, g_error))
        return false;
    Archive a;
    if (j.contains("archive") && !ReadSection(j["archive"], path + ": archive",
                                              { { "deadDays", &a.deadDays },
                                                { "warnDays", &a.warnDays },
                                                { "returnChance", &a.returnChance } },
                                              {}, {}, g_error))
        return false;
    if (a.deadDays <= 0.0 || a.returnChance > 1.0)
    {
        g_error = path + ": archive: deadDays must be more than zero, and returnChance at most 1";
        return false;
    }
    // S6's: expeditions, growing stations and convoys.
    Expeditions e;
    if (j.contains("expeditions") &&
        !ReadSection(j["expeditions"], path + ": expeditions",
                     { { "curiosity", &e.curiosity }, { "hours", &e.hours } },
                     { { "reach", &e.reach } }, {}, g_error))
        return false;
    Growth g;
    if (j.contains("growth") && !ReadSection(j["growth"], path + ": growth",
                                             { { "marketWorth", &g.marketWorth },
                                               { "stationWorth", &g.stationWorth },
                                               { "stationNeed", &g.stationNeed },
                                               { "shipyardWorth", &g.shipyardWorth },
                                               { "shipyardNeed", &g.shipyardNeed } },
                                             { { "stationsPerRegion", &g.stationsPerRegion },
                                               { "marketReach", &g.marketReach },
                                               { "shipyardReach", &g.shipyardReach },
                                               { "shipyardAfter", &g.shipyardAfter } },
                                             {}, g_error))
        return false;
    Convoys c;
    if (j.contains("convoys") &&
        !ReadSection(j["convoys"], path + ": convoys",
                     { { "hop", &c.hop },
                       { "escort", &c.escort },
                       { "escortMax", &c.escortMax },
                       { "escortPerDanger", &c.escortPerDanger },
                       { "hauler", &c.hauler },
                       { "calm", &c.calm },
                       { "policed", &c.policed },
                       { "harm", &c.harm },
                       { "bite", &c.bite },
                       { "turnBack", &c.turnBack },
                       { "balk", &c.balk },
                       { "avoid", &c.avoid },
                       { "wait", &c.wait },
                       { "retryMinutes", &c.retryMinutes } },
                     { { "reach", &c.reach }, { "maxWaits", &c.maxWaits } }, {}, g_error))
        return false;
    // A convoy that takes no time anywhere, or reaches nowhere, would build at once; one with
    // no strength of its own, or danger that is never calm, divides by nothing.
    if (g.marketReach <= 0 || c.hop <= 0.0 || c.reach <= 0 || c.hauler <= 0.0 || c.calm <= 0.0)
    {
        g_error = path + ": growth.marketReach, convoys.hop, convoys.reach, convoys.hauler and "
                         "convoys.calm must be more than zero";
        return false;
    }
    // Shares are at most the whole, and the least escort is not more than the most.
    if (c.policed > 1.0 || c.turnBack > 1.0 || c.escort > c.escortMax)
    {
        g_error = path + ": convoys.policed and convoys.turnBack must be at most 1, and "
                         "convoys.escort at most convoys.escortMax";
        return false;
    }
    // #345's: the jobs plans post.
    Jobs jb;
    if (j.contains("jobs") && !ReadSection(j["jobs"], path + ": jobs",
                                           { { "creditsPerStock", &jb.creditsPerStock },
                                             { "supplyShare", &jb.supplyShare },
                                             { "supplyMarkup", &jb.supplyMarkup },
                                             { "supplyRange", &jb.supplyRange },
                                             { "supplyCut", &jb.supplyCut },
                                             { "escortBase", &jb.escortBase },
                                             { "escortPerJump", &jb.escortPerJump },
                                             { "escortForce", &jb.escortForce },
                                             { "escortSlack", &jb.escortSlack },
                                             { "siegePerKill", &jb.siegePerKill },
                                             { "surveyBase", &jb.surveyBase },
                                             { "surveyPerJump", &jb.surveyPerJump },
                                             { "surveyWait", &jb.surveyWait },
                                             { "surveyWindow", &jb.surveyWindow },
                                             { "raidShare", &jb.raidShare },
                                             { "npcAfter", &jb.npcAfter },
                                             { "rep", &jb.rep },
                                             { "failRep", &jb.failRep },
                                             { "offerLife", &jb.offerLife } },
                                           { { "reach", &jb.reach },
                                             { "stationOffers", &jb.stationOffers },
                                             { "perBoard", &jb.perBoard },
                                             { "supplyMax", &jb.supplyMax },
                                             { "siegeKills", &jb.siegeKills } },
                                           {}, g_error))
        return false;
    // A share of a cost or of a time line is at most the whole; a unit of stock worth nothing
    // would make every job free to post.
    if (jb.supplyShare > 1.0 || jb.supplyCut > 1.0 || jb.creditsPerStock <= 0.0)
    {
        g_error = path + ": jobs.supplyShare and jobs.supplyCut must be at most 1, and "
                         "jobs.creditsPerStock more than zero";
        return false;
    }
    // An offer that lives no time is a board drawn anew at every look (#425).
    if (jb.offerLife <= 0.0 || jb.stationOffers < 0)
    {
        g_error = path + ": jobs.offerLife must be more than zero, and jobs.stationOffers "
                         "not negative";
        return false;
    }
    // #343's and #407's: the contracts a short market posts.
    Contracts ct;
    if (j.contains("contracts") && !ReadSection(j["contracts"], path + ": contracts",
                                                { { "every", &ct.every },
                                                  { "shortAt", &ct.shortAt },
                                                  { "fillTo", &ct.fillTo },
                                                  { "premium", &ct.premium },
                                                  { "premiumShort", &ct.premiumShort },
                                                  { "sourceMargin", &ct.sourceMargin },
                                                  { "hours", &ct.hours },
                                                  { "rep", &ct.rep } },
                                                { { "minAmount", &ct.minAmount },
                                                  { "maxAmount", &ct.maxAmount },
                                                  { "sourceReach", &ct.sourceReach },
                                                  { "perMarket", &ct.perMarket },
                                                  { "perBoard", &ct.perBoard } },
                                                {}, g_error))
        return false;
    // A premium of the whole window or more would pay what buying here costs -- a contract
    // filled from the market it is for would make money; and a contract must ask for
    // something, by some time, of a market short of less than it is filled to.
    if (ct.every <= 0.0 || ct.hours <= 0.0 || ct.premium + ct.premiumShort >= 1.0 ||
        ct.shortAt > ct.fillTo || ct.fillTo > 1.0 || ct.minAmount <= 0 ||
        ct.maxAmount < ct.minAmount)
    {
        g_error = path + ": contracts: every, hours and minAmount must be more than zero, "
                         "maxAmount at least minAmount, shortAt at most fillTo at most 1, and "
                         "premium and premiumShort together less than 1";
        return false;
    }
    // S9's and #346's: roaming holes and the scanner.
    Holes h;
    if (j.contains("holes") && !ReadSection(j["holes"], path + ": holes",
                                            { { "epochHours", &h.epochHours },
                                              { "perRegion", &h.perRegion },
                                              { "atCap", &h.atCap },
                                              { "drifted", &h.drifted },
                                              { "minHours", &h.minHours },
                                              { "maxHours", &h.maxHours },
                                              { "smallMass", &h.smallMass },
                                              { "mediumMass", &h.mediumMass },
                                              { "largeMass", &h.largeMass },
                                              { "smallWeight", &h.smallWeight },
                                              { "mediumWeight", &h.mediumWeight },
                                              { "budgetMin", &h.budgetMin },
                                              { "budgetMax", &h.budgetMax },
                                              { "endingHours", &h.endingHours },
                                              { "lowMass", &h.lowMass } },
                                            {}, {}, g_error))
        return false;
    // An epoch of no time would schedule forever; chances and weights are shares.
    if (h.epochHours <= 0.0 || h.minHours <= 0.0 || h.maxHours < h.minHours || h.budgetMin <= 0.0 ||
        h.budgetMax < h.budgetMin || h.perRegion > 1.0 || h.atCap > 1.0 || h.drifted > 1.0 ||
        h.smallWeight + h.mediumWeight > 1.0 || h.lowMass > 1.0)
    {
        g_error = path + ": holes: epochHours, minHours and budgetMin must be more than zero, "
                         "the maxima at least the minima, and chances, weights and lowMass "
                         "at most 1";
        return false;
    }
    Scan sc;
    if (j.contains("scan") && !ReadSection(j["scan"], path + ": scan",
                                           { { "seconds", &sc.seconds },
                                             { "power", &sc.power },
                                             { "matterFrom", &sc.matterFrom } },
                                           {}, {}, g_error))
        return false;
    if (sc.seconds <= 0.0 || sc.power <= 0.0)
    {
        g_error = path + ": scan: seconds and power must be more than zero";
        return false;
    }
    Ore oreRules;
    if (j.contains("ore") && !ReadSection(j["ore"], path + ": ore",
                                          { { "margin", &oreRules.margin },
                                            { "fleetTurnover", &oreRules.fleetTurnover } },
                                          {}, {}, g_error))
        return false;
    if (oreRules.margin < 1.0 || oreRules.fleetTurnover < 0.0 || oreRules.fleetTurnover > 1.0)
    {
        g_error = path + ": ore: margin must be at least 1, fleetTurnover between 0 and 1";
        return false;
    }
    // Fields with a life (#617): how they are worked, and the curve a new one follows.
    Fields fieldRules;
    if (j.contains("fields"))
    {
        nlohmann::json section = j["fields"];
        if (section.is_object() && section.contains("curve"))
        {
            nlohmann::json curve = section["curve"];
            section.erase("curve");
            FieldCurve& c = fieldRules.curve;
            if (!ReadSection(curve, path + ": fields.curve",
                             { { "bloomEnd", &c.bloomEnd },
                               { "bloomFrom", &c.bloomFrom },
                               { "richEnd", &c.richEnd },
                               { "thinEnd", &c.thinEnd },
                               { "thinTo", &c.thinTo } },
                             {}, {}, g_error))
                return false;
        }
        if (!ReadSection(section, path + ": fields",
                         { { "yieldFloor", &fieldRules.yieldFloor },
                           { "crew", &fieldRules.crew },
                           { "dockSeconds", &fieldRules.dockSeconds } },
                         {}, {}, g_error))
            return false;
    }
    {
        const FieldCurve& c = fieldRules.curve;
        if (!(c.bloomEnd > 0.0 && c.bloomEnd <= c.richEnd && c.richEnd < c.thinEnd &&
              c.thinEnd < 1.0) ||
            c.bloomFrom > 1.0 || c.thinTo > 1.0 || fieldRules.yieldFloor > 1.0 ||
            fieldRules.crew <= 0.0)
        {
            g_error = path + ": fields: the curve's shares must run 0 < bloomEnd <= richEnd < "
                             "thinEnd < 1, bloomFrom, thinTo and yieldFloor are shares, crew is "
                             "more than zero";
            return false;
        }
    }
    // The world's own events (#617).
    Events eventRules;
    if (j.contains("events"))
    {
        nlohmann::json section = j["events"];
        if (section.is_object() && section.contains("richness"))
        {
            const nlohmann::json& words = section["richness"];
            double                last = 0.0;
            if (!words.is_array() || words.empty())
            {
                g_error = path + ": events: richness is a list of { upTo, word }";
                return false;
            }
            for (const nlohmann::json& w : words)
            {
                if (!w.is_object() || !w.contains("upTo") || !w["upTo"].is_number() ||
                    !w.contains("word") || !w["word"].is_string() ||
                    w["upTo"].get<double>() <= last)
                {
                    g_error = path + ": events: richness is a list of { upTo, word }, upTo rising";
                    return false;
                }
                last = w["upTo"].get<double>();
                eventRules.richness.emplace_back(last, w["word"].get<std::string>());
            }
            section.erase("richness");
        }
        if (section.is_object() && section.contains("frontierFlow"))
        {
            const nlohmann::json& flow = section["frontierFlow"];
            if (!flow.is_object())
            {
                g_error = path + ": events: frontierFlow is an object of ore id to units an hour";
                return false;
            }
            for (auto it = flow.begin(); it != flow.end(); ++it)
            {
                if (!it.value().is_number() || it.value().get<double>() < 0.0)
                {
                    g_error = path + ": events: frontierFlow '" + it.key() +
                              "' is not a number of zero or more";
                    return false;
                }
                eventRules.frontierFlow[it.key()] = it.value().get<double>();
            }
            section.erase("frontierFlow");
        }
        if (!ReadSection(
                section, path + ": events",
                { { "epochHours", &eventRules.epochHours },
                  { "chance", &eventRules.chance },
                  { "shareCentre", &eventRules.shareCentre },
                  { "shareFrontier", &eventRules.shareFrontier },
                  { "bankHours", &eventRules.bankHours },
                  { "minOre", &eventRules.minOre },
                  { "publicOre", &eventRules.publicOre },
                  { "marketWeight", &eventRules.marketWeight },
                  { "nearWeight", &eventRules.nearWeight } },
                { { "preRollEpochs", &eventRules.preRollEpochs }, { "alive", &eventRules.alive } },
                {}, g_error))
            return false;
        if (eventRules.epochHours <= 0.0 || eventRules.chance > 1.0 ||
            eventRules.shareCentre > 1.0 || eventRules.shareFrontier > 1.0)
        {
            g_error = path + ": events: epochHours is above zero, chance and the shares are of 0 "
                             "to 1";
            return false;
        }
    }
    News newsRules;
    if (j.contains("news"))
    {
        if (!ReadSection(j["news"], path + ": news", { { "replayHours", &newsRules.replayHours } },
                         { { "replayMax", &newsRules.replayMax } }, {}, g_error))
            return false;
    }
    // #431 slice 9's: the police's answer to a crime.
    Law lw;
    if (j.contains("law") && !ReadSection(j["law"], path + ": law",
                                          { { "callSeconds", &lw.callSeconds },
                                            { "dropDistance", &lw.dropDistance },
                                            { "gunsFrom", &lw.gunsFrom },
                                            { "highFrom", &lw.highFrom },
                                            { "midFrom", &lw.midFrom },
                                            { "lowFrom", &lw.lowFrom },
                                            { "highDelay", &lw.highDelay },
                                            { "midDelay", &lw.midDelay },
                                            { "lowDelay", &lw.lowDelay },
                                            { "hop", &lw.hop },
                                            { "stay", &lw.stay },
                                            { "launchCost", &lw.launchCost },
                                            { "flagSeconds", &lw.flagSeconds },
                                            { "flagLinger", &lw.flagLinger },
                                            { "statusCrime", &lw.statusCrime },
                                            { "statusKill", &lw.statusKill },
                                            { "statusPirateKill", &lw.statusPirateKill },
                                            { "statusPerDay", &lw.statusPerDay },
                                            { "onSightBelow", &lw.onSightBelow },
                                            { "onSightFrom", &lw.onSightFrom } },
                                          { { "highLocal", &lw.highLocal },
                                            { "midLocal", &lw.midLocal },
                                            { "lowLocal", &lw.lowLocal },
                                            { "highLaunch", &lw.highLaunch },
                                            { "midLaunch", &lw.midLaunch },
                                            { "lowLaunch", &lw.lowLaunch },
                                            { "highReach", &lw.highReach },
                                            { "midReach", &lw.midReach },
                                            { "lowReach", &lw.lowReach },
                                            { "highCalled", &lw.highCalled },
                                            { "midCalled", &lw.midCalled },
                                            { "lowCalled", &lw.lowCalled } },
                                          {}, g_error))
        return false;
    // The bands are security, high above middle above low; a call that holds no time would
    // bring the whole force again with every shot.
    if (lw.callSeconds <= 0.0 || lw.stay <= 0.0 || lw.lowFrom > lw.midFrom ||
        lw.midFrom > lw.highFrom || lw.highFrom > 1.0 || lw.gunsFrom > 1.0 ||
        lw.flagSeconds <= 0.0 || lw.onSightFrom > 1.0)
    {
        g_error = path + ": law: callSeconds, stay and flagSeconds must be more than zero, "
                         "lowFrom at most midFrom at most highFrom at most 1, and gunsFrom and "
                         "onSightFrom at most 1";
        return false;
    }
    // Slice 5's (#431): influence, and the most a holder may tax.
    Influence inf;
    if (j.contains("influence") && !ReadSection(j["influence"], path + ": influence",
                                                { { "outpost", &inf.outpost },
                                                  { "market", &inf.market },
                                                  { "station", &inf.station },
                                                  { "anchor", &inf.anchor },
                                                  { "perShip", &inf.perShip },
                                                  { "taxMax", &inf.taxMax } },
                                                {}, {}, g_error))
        return false;
    if (inf.taxMax > 1.0)
    {
        g_error = path + ": influence: taxMax is a share of a trade, at most 1";
        return false;
    }
    // Slice 6's (#431): licences to build in a holder's space.
    Licences lc;
    if (j.contains("licences") && !ReadSection(j["licences"], path + ": licences",
                                               { { "rent", &lc.rent },
                                                 { "periodDays", &lc.periodDays },
                                                 { "graceHours", &lc.graceHours },
                                                 { "standing", &lc.standing },
                                                 { "evict", &lc.evict },
                                                 { "share", &lc.share },
                                                 { "ceiling", &lc.ceiling },
                                                 { "securityBase", &lc.securityBase },
                                                 { "securitySlope", &lc.securitySlope } },
                                               {}, {}, g_error))
        return false;
    if (lc.ceiling > 0.0 && lc.ceiling < lc.rent)
    {
        g_error = path + ": licences: the ceiling is below the rent it caps";
        return false;
    }
    if (lc.periodDays <= 0.0)
    {
        g_error = path + ": licences: periodDays must be more than zero";
        return false;
    }
    // Personal hangars at NPC stations (#472).
    Hangars hg;
    if (j.contains("hangars") &&
        !ReadSection(j["hangars"], path + ": hangars",
                     { { "rentPerUnit", &hg.rentPerUnit }, { "periodDays", &hg.periodDays } },
                     { { "freeUnits", &hg.freeUnits } }, {}, g_error))
        return false;
    if (hg.periodDays <= 0.0)
    {
        g_error = path + ": hangars: periodDays must be more than zero";
        return false;
    }
    // A corporation's office at an NPC station (#572, slice 12).
    Offices of;
    if (j.contains("offices") && !ReadSection(j["offices"], path + ": offices",
                                              { { "rent", &of.rent },
                                                { "periodDays", &of.periodDays },
                                                { "graceHours", &of.graceHours } },
                                              { { "units", &of.units } }, {}, g_error))
        return false;
    if (of.periodDays <= 0.0 || of.rent < 0.0 || of.units <= 0)
    {
        g_error = path + ": offices: periodDays and units must be more than zero, rent not below";
        return false;
    }
    // Exchange between pilots (#473).
    Exchange ex;
    if (j.contains("exchange") && !ReadSection(j["exchange"], path + ": exchange",
                                               { { "postingFee", &ex.postingFee },
                                                 { "defaultDays", &ex.defaultDays },
                                                 { "maxDays", &ex.maxDays },
                                                 { "warnRatio", &ex.warnRatio } },
                                               { { "maxOpen", &ex.maxOpen } }, {}, g_error))
        return false;
    if (ex.postingFee < 0.0 || ex.maxOpen < 1 || ex.defaultDays <= 0.0 ||
        ex.maxDays < ex.defaultDays || ex.warnRatio <= 1.0)
    {
        g_error = path + ": exchange: a fee not below zero, maxOpen at least 1, defaultDays "
                         "above zero and no more than maxDays, warnRatio above 1";
        return false;
    }
    // What a lost ship's wreck keeps of its fitted modules (#472 slice 10).
    Wrecks wr;
    if (j.contains("wrecks") &&
        !ReadSection(j["wrecks"], path + ": wrecks", { { "moduleShare", &wr.moduleShare } }, {}, {},
                     g_error))
        return false;
    if (wr.moduleShare < 0.0 || wr.moduleShare > 1.0)
    {
        g_error = path + ": wrecks: moduleShare is a share, 0 to 1";
        return false;
    }
    // The NPC delivery service (#472).
    Deliveries dl;
    if (j.contains("deliveries") && !ReadSection(j["deliveries"], path + ": deliveries",
                                                 { { "rate", &dl.rate },
                                                   { "minFee", &dl.minFee },
                                                   { "insure", &dl.insure },
                                                   { "hoursPerJump", &dl.hoursPerJump },
                                                   { "minHours", &dl.minHours },
                                                   { "sameSystemHours", &dl.sameSystemHours },
                                                   { "riskWeight", &dl.riskWeight },
                                                   { "hostileSurcharge", &dl.hostileSurcharge },
                                                   { "lostHours", &dl.lostHours },
                                                   { "lostFee", &dl.lostFee } },
                                                 {}, {}, g_error))
        return false;
    if (dl.hostileSurcharge < 1.0)
    {
        g_error = path + ": deliveries: hostileSurcharge is a multiple of the fee, one or more";
        return false;
    }
    // Slice 11's (#431): what security does, and how a holder buys it.
    Security sec;
    if (j.contains("security") && !ReadSection(j["security"], path + ": security",
                                               { { "policeSwing", &sec.policeSwing },
                                                 { "policeHalf", &sec.policeHalf },
                                                 { "shipHour", &sec.shipHour },
                                                 { "budgetMax", &sec.budgetMax },
                                                 { "pirateHide", &sec.pirateHide },
                                                 { "pirateSeedBelow", &sec.pirateSeedBelow },
                                                 { "pirateSeedPerStep", &sec.pirateSeedPerStep },
                                                 { "pirateLurkBelow", &sec.pirateLurkBelow },
                                                 { "payAtZero", &sec.payAtZero },
                                                 { "oreAtZero", &sec.oreAtZero } },
                                               { { "shipsMax", &sec.shipsMax } }, {}, g_error))
        return false;
    if (sec.policeSwing > 1.0 || sec.pirateHide > 1.0 || sec.policeHalf <= 0.0 ||
        sec.shipHour <= 0.0 || sec.pirateSeedPerStep < 0.0 || sec.payAtZero < 1.0 ||
        sec.oreAtZero < 1.0)
    {
        g_error = path + ": security: policeSwing and pirateHide must be at most 1, policeHalf "
                         "and shipHour more than zero, and payAtZero and oreAtZero at least 1 "
                         "(lower security never pays less)";
        return false;
    }
    // Slice 12's (#431): a corporation's patrols, and the server's limits on them.
    Patrols pat;
    if (j.contains("patrols") &&
        !ReadSection(j["patrols"], path + ": patrols",
                     { { "shipHour", &pat.shipHour }, { "regrowHours", &pat.regrowHours } },
                     { { "shipsMax", &pat.shipsMax }, { "systemMax", &pat.systemMax } }, {},
                     g_error))
        return false;
    if (pat.regrowHours <= 0.0 || pat.systemMax > pat.shipsMax)
    {
        g_error = path + ": patrols: regrowHours must be more than zero, and systemMax at most "
                         "shipsMax";
        return false;
    }
    // Slice 16's (#431, #346): what a faction pays for charts.
    Charts ch;
    if (j.contains("charts") && !ReadSection(j["charts"], path + ": charts",
                                             { { "system", &ch.system },
                                               { "station", &ch.station },
                                               { "structure", &ch.structure },
                                               { "find", &ch.find },
                                               { "halfLifeHours", &ch.halfLifeHours },
                                               { "rarity", &ch.rarity } },
                                             {}, {}, g_error))
        return false;
    if (ch.halfLifeHours <= 0.0)
    {
        g_error = path + ": charts: halfLifeHours must be more than zero";
        return false;
    }
    // #464's: what a region's NPCs fly. `cultures` is an object of objects, read apart.
    Styles sty;
    if (j.contains("styles"))
    {
        json rest = j["styles"];
        if (rest.is_object() && rest.contains("cultures"))
        {
            const json cs = rest["cultures"];
            rest.erase("cultures");
            if (!cs.is_object())
            {
                g_error = path + ": styles: 'cultures' is not an object of culture -> weights";
                return false;
            }
            for (auto c = cs.begin(); c != cs.end(); ++c)
            {
                if (!c.value().is_object())
                {
                    g_error = path + ": styles: culture '" + c.key() + "' is not an object";
                    return false;
                }
                auto& weights = sty.cultures[c.key()];
                for (auto w = c.value().begin(); w != c.value().end(); ++w)
                {
                    if (!w.value().is_number() || w.value().get<double>() < 0.0)
                    {
                        g_error = path + ": styles: culture '" + c.key() + "': '" + w.key() +
                                  "' is not a weight of zero or more";
                        return false;
                    }
                    weights[w.key()] = w.value().get<double>();
                }
            }
        }
        if (!ReadSection(rest, path + ": styles",
                         { { "culture", &sty.culture },
                           { "hours", &sty.hours },
                           { "dearAt", &sty.dearAt },
                           { "holdingIncome", &sty.holdingIncome },
                           { "defensiveBelow", &sty.defensiveBelow },
                           { "foundingHours", &sty.foundingHours },
                           { "refitHalfLifeHours", &sty.refitHalfLifeHours },
                           { "captureShare", &sty.captureShare } },
                         {}, {}, g_error))
            return false;
        if (!(sty.refitHalfLifeHours > 0.0))
        {
            g_error = path + ": styles: 'refitHalfLifeHours' must be above zero";
            return false;
        }
        if (sty.captureShare < 0.0 || sty.captureShare > 1.0)
        {
            g_error = path + ": styles: 'captureShare' is a share, 0 to 1";
            return false;
        }
        if (sty.culture > 1.0 || sty.defensiveBelow > 1.0 || sty.dearAt < 1.0)
        {
            g_error = path + ": styles: 'culture' and 'defensiveBelow' are shares, at most 1, "
                             "and 'dearAt' is at least 1 (the base price is never dear)";
            return false;
        }
    }
    g_tide = t;
    g_mouths = m;
    g_archive = a;
    g_expeditions = e;
    g_growth = g;
    g_convoys = c;
    g_jobs = jb;
    g_contracts = ct;
    g_holes = h;
    g_scan = sc;
    g_ore = oreRules;
    g_fields = fieldRules;
    g_events = eventRules;
    g_news = newsRules;
    g_law = lw;
    g_influence = inf;
    g_licences = lc;
    g_hangars = hg;
    g_offices = of;
    g_exchange = ex;
    g_wrecks = wr;
    g_deliveries = dl;
    g_security = sec;
    g_patrols = pat;
    g_charts = ch;
    g_styles = sty;
    return true;
}

const std::string& Error()
{
    return g_error;
}

const Tide& TideRules()
{
    return g_tide;
}

const Mouths& MouthRules()
{
    return g_mouths;
}

const Archive& ArchiveRules()
{
    return g_archive;
}

void SetTideRules(const Tide& t)
{
    g_tide = t;
}

void SetMouthRules(const Mouths& m)
{
    g_mouths = m;
}

void SetArchiveRules(const Archive& a)
{
    g_archive = a;
}

const Expeditions& ExpeditionRules()
{
    return g_expeditions;
}

const Growth& GrowthRules()
{
    return g_growth;
}

const Convoys& ConvoyRules()
{
    return g_convoys;
}

void SetExpeditionRules(const Expeditions& e)
{
    g_expeditions = e;
}

void SetGrowthRules(const Growth& g)
{
    g_growth = g;
}

void SetConvoyRules(const Convoys& c)
{
    g_convoys = c;
}

const Jobs& JobRules()
{
    return g_jobs;
}

void SetJobRules(const Jobs& j)
{
    g_jobs = j;
}

const Contracts& ContractRules()
{
    return g_contracts;
}

void SetContractRules(const Contracts& c)
{
    g_contracts = c;
}

const Holes& HoleRules()
{
    return g_holes;
}

const Scan& ScanRules()
{
    return g_scan;
}

const Ore& OreRules()
{
    return g_ore;
}

void SetOreRules(const Ore& o)
{
    g_ore = o;
}

const Fields& FieldRules()
{
    return g_fields;
}

void SetFieldRules(const Fields& f)
{
    g_fields = f;
}

const Events& EventRules()
{
    return g_events;
}

const News& NewsRules()
{
    return g_news;
}

void SetNewsRules(const News& n)
{
    g_news = n;
}

void SetEventRules(const Events& e)
{
    g_events = e;
}

void SetHoleRules(const Holes& h)
{
    g_holes = h;
}

void SetScanRules(const Scan& s)
{
    g_scan = s;
}

const Law& LawRules()
{
    return g_law;
}

void SetLawRules(const Law& l)
{
    g_law = l;
}

const Influence& InfluenceRules()
{
    return g_influence;
}

void SetInfluenceRules(const Influence& i)
{
    g_influence = i;
}

const Licences& LicenceRules()
{
    return g_licences;
}

const Hangars& HangarRules()
{
    return g_hangars;
}

void SetHangarRules(const Hangars& h)
{
    g_hangars = h;
}

const Exchange& ExchangeRules()
{
    return g_exchange;
}

void SetExchangeRules(const Exchange& e)
{
    g_exchange = e;
}

const Offices& OfficeRules()
{
    return g_offices;
}

void SetOfficeRules(const Offices& o)
{
    g_offices = o;
}

void SetWreckRules(const Wrecks& w)
{
    g_wrecks = w;
}

const Wrecks& WreckRules()
{
    return g_wrecks;
}

const Deliveries& DeliveryRules()
{
    return g_deliveries;
}

void SetDeliveryRules(const Deliveries& d)
{
    g_deliveries = d;
}

void SetLicenceRules(const Licences& l)
{
    g_licences = l;
}

const Security& SecurityRules()
{
    return g_security;
}

void SetSecurityRules(const Security& s)
{
    g_security = s;
}

const Patrols& PatrolRules()
{
    return g_patrols;
}

void SetPatrolRules(const Patrols& p)
{
    g_patrols = p;
}

const Charts& ChartRules()
{
    return g_charts;
}

void SetChartRules(const Charts& c)
{
    g_charts = c;
}

const Styles& StyleRules()
{
    return g_styles;
}

void SetStyleRules(const Styles& s)
{
    g_styles = s;
}

}  // namespace WorldRules
