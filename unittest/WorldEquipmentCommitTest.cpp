#include <AYInventory/WorldEquipmentCommit.h>
#include <AYAbility/Ability.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace i = ayt::inventory;
namespace s = ayt::stats;
namespace a = ayt::ability;
namespace fs = std::filesystem;

namespace {
void check(bool condition, const char* message)
{ if (!condition) throw std::runtime_error(message); }
template<class T, class E> void check(const std::expected<T, E>& result,
                                     const char* message)
{ check(result.has_value(), message); }

std::shared_ptr<const a::Catalog> catalog()
{
    a::ActionDefinition action{.id=10,.behaviorId=a::fire::Behavior,.defaults={
        {a::fire::Amount,a::Unit::Amount,10},
        {a::fire::IntervalTicks,a::Unit::Ticks,4},
        {a::fire::MinimumIntervalTicks,a::Unit::Ticks,2},
        {a::fire::IntervalStepTicks,a::Unit::Ticks,1},
        {a::fire::StreakResetTicks,a::Unit::Ticks,4},
        {a::fire::MagazineCapacity,a::Unit::Count,6},
        {a::fire::ReloadTicks,a::Unit::Ticks,3},
        {a::fire::Projectiles,a::Unit::Count,1},
        {a::fire::SkillCooldownTicks,a::Unit::Ticks,0}}};
    a::EquipmentActionConfig equipment{.id=101,.action=10};
    auto built = a::Catalog::compile({action}, {equipment}, {});
    check(built, "ability catalog");
    return *built;
}
s::StatSet stats()
{
    s::Definition attack{.name="attack",.mode=s::Mode::Advanced,
        .initial=10,.zones={{1,s::ZoneOp::Flat}}};
    auto schema = s::Schema::compile({attack});
    check(schema, "stat schema");
    auto set = s::StatSet::create(*schema);
    check(set, "stat set");
    return std::move(*set);
}
i::Store store()
{
    i::Definition sword;
    sword.id = "sword";
    sword.equipSlots = {"hand"};
    sword.abilityConfiguration = 101;
    sword.statBonuses = {{s::statId("attack"), 5}};
    auto built = i::Store::create(1, {sword});
    check(built, "item catalog");
    auto value = std::move(*built);
    check(value.addEquipmentOwner({"hero", {"hand"}}), "hero equipment owner");
    check(value.createItem({"sword-1", "sword", 1,
        {i::Place::World, "11111111111111111111111111111111", {}}}),
        "world sword");
    return value;
}
const i::ModifierFactory factory = [](const i::Store::EquippedProfile& profile,
                                       std::size_t index) {
    const auto& bonus = profile.statBonuses[index];
    return s::Modifier{.handle=profile.abilityBindingId*16+index+1,
        .effect=profile.abilityBindingId,.rule=index+1,
        .target=bonus.statId,.zone=1,.value=bonus.flat};
};

struct PickupHost final : i::IDurablePickupHost {
    bool present = true;
    i::Result<void> validateCurrent(const i::InteractionCandidate&,
                                    std::string_view) override { return {}; }
    i::Result<void> authorize(const i::InteractionCandidate&,
                              std::string_view) override { return {}; }
    i::Result<void> consumeWorldPickup(const i::InteractionCandidate&) override
    { return std::unexpected(i::Diagnostic{i::Error::Invalid, "wrong path"}); }
    i::Result<void> cleanupCommittedPickup(const i::InteractionCandidate&) override
    { present = false; return {}; }
};

bool restoresStatsOnlyEquipment(ayt::app::SaveGameService& saves, bool group)
{
    const auto attack = s::statId("attack");
    const i::Location world{i::Place::World, "cccccccccccccccccccccccccccccccc", {}};
    const i::Location chest{i::Place::Equipment, "alpha", "chest"};
    i::Definition armour;
    armour.id = "armour";
    armour.equipSlots = {"chest"};
    armour.statBonuses = {{attack, 3}};
    auto fresh = i::Store::create(1, {armour});
    check(fresh, "stat-only equipment catalog");
    check(fresh->addEquipmentOwner({"alpha", {"chest"}}), "stat-only actor owner");
    check(fresh->addEquipmentOwner({"beta", {"chest"}}), "empty actor owner");
    check(fresh->createItem({"armour-1", "armour", 1, world}), "world armour");
    auto liveStore = *fresh;
    auto restoredStore = *fresh;
    ayt::app::WorldStateLedger liveLedger, restoredLedger;
    auto liveStats = stats();
    auto restoredStats = stats();
    auto liveEmptyStats = stats();
    auto restoredEmptyStats = stats();
    a::Runtime liveAbility(catalog());
    a::Runtime restoredAbility(catalog());
    const a::Identity alpha{1,20,1}, beta{1,21,1};
    auto liveProjection = i::EquipmentProjection::create(alpha, 1);
    auto restoredProjection = i::EquipmentProjection::create(alpha, 1);
    auto liveEmptyProjection = i::EquipmentProjection::create(beta, 1);
    auto restoredEmptyProjection = i::EquipmentProjection::create(beta, 1);
    check(liveProjection && restoredProjection && liveEmptyProjection
        && restoredEmptyProjection, "stat-only projections");
    const i::ModifierFactory modifier = [](const auto& profile, std::size_t index) {
        const auto& bonus = profile.statBonuses[index];
        return s::Modifier{.handle=1200+index,.effect=1200,.rule=index+1,
            .target=bonus.statId,.zone=1,.value=bonus.flat};
    };
    const auto roundTrip = [&](auto& liveAdapter, auto& restoredAdapter, const char* slot) {
        PickupHost host;
        i::WorldItemCommit commit(liveStore, liveLedger, saves, slot);
        const i::InteractionCandidate pickup{i::InteractionCandidate::Kind::Pickup,
            world.ownerId, "armour-1", 1.0};
        auto picked = commit.pickup(host, pickup, "alpha", chest,
            "equip-armour-1", "equip/armour-1", liveAdapter.extension());
        check(picked && picked->status == i::WorldCommitStatus::Committed
            && liveStats.read(attack)->effective == 13 && !host.present,
            "stat-only armour pickup must commit");
        check(!liveAbility.equipped(alpha) && !liveAbility.equipped(beta),
            "pure Stats commits must not create Ability actors");
        auto restored = i::restoreWorldItemCommitSlot(restoredStore, restoredLedger,
            saves, slot, [&](ayt::app::SaveParticipantBundle& bundle, std::string& error) {
                return restoredAdapter.registerRestoreSections(bundle, error);
            }, {}, [&](const i::Store& candidate,
                       const ayt::app::WorldStateLedger& candidateLedger, std::string& error) {
                return restoredAdapter.prepareRestored(candidate, candidateLedger, error);
            }, [&](std::string& error) { return restoredAdapter.publishRestoredChecked(error); });
        if (!restored) {
            std::cerr << slot << ": " << restored.error().message << '\n';
            check(restoredStore.findItem("armour-1")->location == world
                && restoredStats.read(attack)->effective == 10,
                "failed restore must leave the active Store and Stats unchanged");
            return false;
        }
        return true;
    };

    bool restored = false;
    if (group) {
        i::WorldEquipmentGroupCommitAdapter live(liveAbility, {
            {&liveStats, &*liveProjection, "alpha", "", modifier},
            {&liveEmptyStats, &*liveEmptyProjection, "beta", "", modifier}}, "party");
        i::WorldEquipmentGroupCommitAdapter reload(restoredAbility, {
            {&restoredStats, &*restoredProjection, "alpha", "", modifier},
            {&restoredEmptyStats, &*restoredEmptyProjection, "beta", "", modifier}}, "party");
        restored = roundTrip(live, reload, "stats-only-group");
    } else {
        i::WorldEquipmentCommitAdapter live(liveStats, liveAbility, *liveProjection,
            "alpha", "", "alpha-equipment", modifier);
        i::WorldEquipmentCommitAdapter reload(restoredStats, restoredAbility,
            *restoredProjection, "alpha", "", "alpha-equipment", modifier);
        restored = roundTrip(live, reload, "stats-only-single");
    }
    if (!restored) return false;
    check(restoredStore.findItem("armour-1")->location == chest
        && restoredStats.read(attack)->effective == 13
        && restoredEmptyStats.read(attack)->effective == 10
        && restoredLedger.hasReceipt("equip-armour-1")
        && !restoredAbility.equipped(alpha) && !restoredAbility.equipped(beta),
        "restore recovers Stats, ownership and receipt without Ability actors");
    return true;
}
}

int main()
{
    try {
        const fs::path root = fs::path(AY_INVENTORY_WORLD_EQUIPMENT_TEST_ROOT);
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root, ec);
        check(!ec, "save root");
        const fs::path blocked = root / "blocked";
        std::ofstream(blocked) << "file";
        ayt::app::SaveGameService unavailable({blocked.string(), "equipment"});
        ayt::app::SaveGameService saves({root.string(), "equipment"});
        auto activeStore = store();
        ayt::app::WorldStateLedger ledger;
        auto activeStats = stats();
        a::Runtime activeAbility(catalog());
        const a::Identity hero{1,10,1}, sword{1,1,1};
        auto activeProjection = i::EquipmentProjection::create(hero, 1);
        check(activeProjection, "equipment projection");
        i::WorldEquipmentCommitAdapter adapter(activeStats, activeAbility,
            *activeProjection, "hero", "sword-1", "hero-equipment", factory);
        const i::InteractionCandidate pickup{i::InteractionCandidate::Kind::Pickup,
            "11111111111111111111111111111111", "sword-1", 1.0};
        const i::Location hand{i::Place::Equipment, "hero", "hand"};
        PickupHost host;
        i::WorldItemCommit blockedCommit(activeStore, ledger, unavailable, "slot");
        check(!blockedCommit.pickup(host, pickup, "hero", hand,
            "equip-sword-1", "equip/sword-1", adapter.extension()),
            "save failure rejects direct equipment pickup");
        check(activeStore.findItem("sword-1")->location.place == i::Place::World
            && activeStats.read(s::statId("attack"))->effective == 10
            && !activeAbility.equipment(sword) && host.present,
            "save fault preserves Store, Stats, Ability and World");

        i::WorldItemCommit commit(activeStore, ledger, saves, "slot");
        auto picked = commit.pickup(host, pickup, "hero", hand,
            "equip-sword-1", "equip/sword-1", adapter.extension());
        check(picked && picked->status == i::WorldCommitStatus::Committed,
            "direct equipment pickup committed");
        check(activeStore.findItem("sword-1")->location == hand
            && activeStats.read(s::statId("attack"))->effective == 15
            && activeAbility.equipped(hero)->value() == sword && !host.present,
            "live equipment effects and World agree");

        auto restoredStore = store();
        ayt::app::WorldStateLedger restoredLedger;
        auto restoredStats = stats();
        a::Runtime restoredAbility(catalog());
        auto restoredProjection = i::EquipmentProjection::create(hero, 1);
        check(restoredProjection, "restart projection");
        const i::ModifierFactory wrong = [](const i::Store::EquippedProfile& profile,
                                             std::size_t index) {
            auto modifier = factory(profile, index);
            ++modifier.value;
            return modifier;
        };
        i::WorldEquipmentCommitAdapter wrongAdapter(restoredStats,
            restoredAbility, *restoredProjection, "hero", "sword-1",
            "hero-equipment", wrong);
        check(!i::restoreWorldItemCommitSlot(restoredStore, restoredLedger,
            saves, "slot",
            [&](ayt::app::SaveParticipantBundle& bundle, std::string& error) {
                return wrongAdapter.registerRestoreSections(bundle, error);
            }, {},
            [&](const i::Store& candidate,
                const ayt::app::WorldStateLedger& candidateLedger,
                std::string& error) {
                return wrongAdapter.prepareRestored(candidate, candidateLedger,
                                                    error);
            }, [&](std::string& error) {
                return wrongAdapter.publishRestoredChecked(error);
            }), "mismatched projection policy rejects restore");
        check(restoredStore.findItem("sword-1")->location.place
                == i::Place::World
            && restoredStats.read(s::statId("attack"))->effective == 10
            && !restoredAbility.equipment(sword),
            "failed restore leaves all live owners old");

        i::WorldEquipmentCommitAdapter restoredAdapter(restoredStats,
            restoredAbility, *restoredProjection, "hero", "sword-1",
            "hero-equipment", factory);
        check(i::restoreWorldItemCommitSlot(restoredStore, restoredLedger,
            saves, "slot",
            [&](ayt::app::SaveParticipantBundle& bundle, std::string& error) {
                return restoredAdapter.registerRestoreSections(bundle, error);
            }, {},
            [&](const i::Store& candidate,
                const ayt::app::WorldStateLedger& candidateLedger,
                std::string& error) {
                return restoredAdapter.prepareRestored(candidate,
                    candidateLedger, error);
            }, [&](std::string& error) {
                return restoredAdapter.publishRestoredChecked(error);
            }), "restore direct equipment pickup");
        check(restoredStore.findItem("sword-1")->location == hand
            && restoredStats.read(s::statId("attack"))->effective == 15
            && restoredAbility.equipped(hero)->value() == sword
            && restoredLedger.hasReceipt("equip-sword-1"),
            "restart recovers equipment owner, modifier, Ability and receipt");
        // The recovered projection knows which modifier to remove.
        const i::Location bag{i::Place::Container, "bag", "slot"};
        check(restoredStore.addContainer({"bag", {"slot"}}), "stow bag");
        check(restoredStore.transfer("sword-1", hand, bag, "stow-after-load"),
              "stow after restore");
        check(restoredProjection->sync(restoredStore, "hero", "", restoredStats,
                                       restoredAbility, factory),
              "stow recovered projection");
        check(restoredStats.read(s::statId("attack"))->effective == 10
            && !restoredAbility.equipped(hero)->has_value(),
            "restored projection removes equipment effects exactly once");

        auto groupStore = [] {
            i::Definition swordDefinition;
            swordDefinition.id = "sword";
            swordDefinition.equipSlots = {"hand"};
            swordDefinition.abilityConfiguration = 101;
            swordDefinition.statBonuses = {{s::statId("attack"), 5}};
            auto built = i::Store::create(1, {swordDefinition});
            check(built, "group item catalog");
            auto value = std::move(*built);
            check(value.addEquipmentOwner({"alpha", {"hand"}})
                && value.addEquipmentOwner({"beta", {"hand"}})
                && value.createItem({"sword-a", "sword", 1,
                    {i::Place::World,
                     "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", {}}})
                && value.createItem({"sword-b", "sword", 1,
                    {i::Place::World,
                     "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", {}}}),
                "two World swords and equipment owners");
            return value;
        };
        auto partyStore = groupStore();
        ayt::app::WorldStateLedger partyLedger;
        auto alphaStats = stats(), betaStats = stats();
        a::Runtime partyAbility(catalog());
        const a::Identity alpha{1,10,1}, beta{1,20,1};
        auto alphaProjection = i::EquipmentProjection::create(alpha, 1);
        auto betaProjection = i::EquipmentProjection::create(beta, 1);
        check(alphaProjection && betaProjection, "group projections");
        i::WorldEquipmentGroupCommitAdapter partyAdapter(partyAbility,
            {{&alphaStats, &*alphaProjection, "alpha", "sword-a", factory},
             {&betaStats, &*betaProjection, "beta", "sword-b", factory}},
            "party-equipment");
        const std::vector<i::WorldBatchPickup> pickups{
            {{i::InteractionCandidate::Kind::Pickup,
                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "sword-a", 1.0},
             {i::Place::Equipment, "alpha", "hand"}},
            {{i::InteractionCandidate::Kind::Pickup,
                "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", "sword-b", 1.0},
             {i::Place::Equipment, "beta", "hand"}}};
        PickupHost partyHost;
        i::WorldItemCommit blockedParty(partyStore, partyLedger,
            unavailable, "party-slot");
        check(!blockedParty.pickupBatch(partyHost, pickups, "leader",
            "equip-party", "party/equipment-v1", partyAdapter.extension())
            && partyStore.findItem("sword-a")->location.place
                == i::Place::World
            && partyStore.findItem("sword-b")->location.place
                == i::Place::World
            && alphaStats.read(s::statId("attack"))->effective == 10
            && betaStats.read(s::statId("attack"))->effective == 10,
            "group save failure keeps all actors and items unchanged");
        i::WorldItemCommit partyCommit(partyStore, partyLedger,
            saves, "party-slot");
        const auto groupPicked = partyCommit.pickupBatch(partyHost,
            pickups, "leader", "equip-party", "party/equipment-v1",
            partyAdapter.extension());
        check(groupPicked
            && groupPicked->status == i::WorldCommitStatus::Committed
            && alphaStats.read(s::statId("attack"))->effective == 15
            && betaStats.read(s::statId("attack"))->effective == 15
            && partyAbility.equipped(alpha)->has_value()
            && partyAbility.equipped(beta)->has_value(),
            "one slot publishes both Stats and one shared Ability runtime");

        auto reloadedPartyStore = groupStore();
        ayt::app::WorldStateLedger reloadedPartyLedger;
        auto reloadedAlphaStats = stats(), reloadedBetaStats = stats();
        a::Runtime reloadedPartyAbility(catalog());
        auto reloadedAlphaProjection = i::EquipmentProjection::create(alpha, 1);
        auto reloadedBetaProjection = i::EquipmentProjection::create(beta, 1);
        check(reloadedAlphaProjection && reloadedBetaProjection,
              "restart group projections");
        i::WorldEquipmentGroupCommitAdapter wrongPartyAdapter(
            reloadedPartyAbility,
            {{&reloadedAlphaStats, &*reloadedAlphaProjection,
                "alpha", "sword-a", factory},
             {&reloadedBetaStats, &*reloadedBetaProjection,
                "beta", "sword-b", wrong}}, "party-equipment");
        check(!i::restoreWorldItemCommitSlot(reloadedPartyStore,
            reloadedPartyLedger, saves, "party-slot",
            [&](ayt::app::SaveParticipantBundle& bundle,
                std::string& error) {
                return wrongPartyAdapter.registerRestoreSections(
                    bundle, error);
            }, {},
            [&](const i::Store& candidate,
                const ayt::app::WorldStateLedger& candidateLedger,
                std::string& error) {
                return wrongPartyAdapter.prepareRestored(candidate,
                    candidateLedger, error);
            }, [&](std::string& error) {
                return wrongPartyAdapter.publishRestoredChecked(error);
            })
            && reloadedPartyStore.findItem("sword-a")->location.place
                == i::Place::World
            && reloadedPartyStore.findItem("sword-b")->location.place
                == i::Place::World
            && reloadedAlphaStats.read(s::statId("attack"))->effective == 10
            && reloadedBetaStats.read(s::statId("attack"))->effective == 10,
            "second actor policy mismatch rejects whole group restore");
        i::WorldEquipmentGroupCommitAdapter restoredPartyAdapter(
            reloadedPartyAbility,
            {{&reloadedAlphaStats, &*reloadedAlphaProjection,
                "alpha", "sword-a", factory},
             {&reloadedBetaStats, &*reloadedBetaProjection,
                "beta", "sword-b", factory}}, "party-equipment");
        check(i::restoreWorldItemCommitSlot(reloadedPartyStore,
            reloadedPartyLedger, saves, "party-slot",
            [&](ayt::app::SaveParticipantBundle& bundle,
                std::string& error) {
                return restoredPartyAdapter.registerRestoreSections(
                    bundle, error);
            }, {},
            [&](const i::Store& candidate,
                const ayt::app::WorldStateLedger& candidateLedger,
                std::string& error) {
                return restoredPartyAdapter.prepareRestored(candidate,
                    candidateLedger, error);
            }, [&](std::string& error) {
                return restoredPartyAdapter.publishRestoredChecked(error);
            }), "restart both equipment owners from one slot");
        check(reloadedPartyStore.findItem("sword-a")->location
                == pickups[0].destination
            && reloadedPartyStore.findItem("sword-b")->location
                == pickups[1].destination
            && reloadedAlphaStats.read(s::statId("attack"))->effective == 15
            && reloadedBetaStats.read(s::statId("attack"))->effective == 15
            && reloadedPartyAbility.equipped(alpha)->has_value()
            && reloadedPartyAbility.equipped(beta)->has_value(),
            "restart restores both Stats and shared Ability once");
        const bool statsOnlySingle = restoresStatsOnlyEquipment(saves, false);
        const bool statsOnlyGroup = restoresStatsOnlyEquipment(saves, true);
        check(statsOnlySingle && statsOnlyGroup, "restore pure Stats equipment");
        fs::remove_all(root, ec);
        std::cout << "AYInventory: durable equipment pickup and restart passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "AYInventory World equipment commit: " << ex.what() << '\n';
        return 1;
    }
}
