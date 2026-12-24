// Follow subsystem tests.
//
// Whole slots, through FollowManager, are tested in tests/follow/.
//
// Two layers here, both on synthetic worlds with anonymous ids
// (physics/contract, never named after real places — see
// feedback_tests_name_physics_not_scenarios):
//   1. Config contract: the follows: list and the schema guards that keep a
//      scenario honest.
//   2. Pool venues, the one helper behind a slot tested directly.
#include <string>
#include <vector>

#include "core/config.h"
#include "core/world_state.h"
#include "doctest.h"
#include "follow/follow_fixtures.h"
#include "loaders/config_loader.h"
#include "simulation/follow_rules/bindings.h"
#include "test_utils.h"

using namespace june;
using namespace june::follow_fixtures;

// ===========================================================================
// Config contract
// ===========================================================================

// Write a coordinated_encounters YAML body to a temp file and parse its follow
// rules. The encounters loader runs too, as loadAll does: it owns the file's
// top-level key check.
static FollowRulesConfig parseCE(const std::string& body) {
  ScopedTestFiles files{"follow_test_ce"};
  const auto path = files.write("config.yaml",
                                "coordinated_encounters:\n"
                                "  enabled: false\n"
                                "  encounters: []\n" +
                                    body);
  ConfigLoader::loadCoordinatedEncounters(path.string());
  return ConfigLoader::loadFollowRules(path.string());
}

TEST_CASE("a one-rule follows list parses its fields") {
  auto cfg = parseCE(
      "  follows:\n"
      "    - enabled: true\n"
      "      pool:\n"
      "        venue_types: [household]\n"
      "      establishment: stochastic\n"
      "      probability: 0.5\n");
  REQUIRE(cfg.rules.size() == 1);
  CHECK(cfg.rules[0].enabled);
  CHECK(cfg.rules[0].pool.venue_types == std::vector<std::string>{"household"});
  CHECK(cfg.rules[0].establishment == FollowConfig::Establishment::Stochastic);
  CHECK(cfg.rules[0].probability == doctest::Approx(0.5));
  // An un-named rule takes its list position as its name.
  CHECK(cfg.rules[0].name == "0");
}

TEST_CASE("follows: parses a list of rules in order with their fields") {
  auto cfg = parseCE(
      "  follows:\n"
      "    - name: infants\n"
      "      enabled: true\n"
      "      pool:\n"
      "        venue_types: [household]\n"
      "      establishment: criteria\n"
      "      span: standing\n"
      "      eligibility:\n"
      "        - property: age\n"
      "          operator: \"<\"\n"
      "          value: 5\n"
      "    - name: friends\n"
      "      enabled: true\n"
      "      pool:\n"
      "        network: friendships\n"
      "      establishment: stochastic\n"
      "      span: hop\n");
  REQUIRE(cfg.rules.size() == 2);
  CHECK(cfg.rules[0].name == "infants");
  CHECK(cfg.rules[0].usesCriteria());
  CHECK(cfg.rules[0].span == FollowConfig::Span::Standing);
  REQUIRE(cfg.rules[0].follower.size() == 1);
  CHECK(cfg.rules[0].follower[0].property_path == "age");
  CHECK(cfg.rules[0].follower[0].operator_type == "<");
  CHECK(std::get<int>(cfg.rules[0].follower[0].value) == 5);
  CHECK(cfg.rules[1].name == "friends");
  CHECK(cfg.rules[1].usesNetwork());
  CHECK(cfg.rules[1].span == FollowConfig::Span::Hop);
}

TEST_CASE("eligibility written as a mapping is rejected, not read as empty") {
  // An empty criteria list matches everyone, so a mapping quietly ignored here
  // would enrol the whole world instead of the toddlers the scenario meant.
  CHECK_THROWS(
      parseCE("  follows:\n"
              "    - name: infants\n"
              "      enabled: true\n"
              "      pool:\n"
              "        venue_types: [household]\n"
              "      establishment: criteria\n"
              "      eligibility:\n"
              "        max_age: 5\n"));
}

TEST_CASE("an un-named rule defaults its name to its list index") {
  auto cfg = parseCE(
      "  follows:\n"
      "    - enabled: true\n"
      "      pool:\n"
      "        venue_types: [household]\n"
      "    - enabled: true\n"
      "      pool:\n"
      "        network: friendships\n");
  REQUIRE(cfg.rules.size() == 2);
  CHECK(cfg.rules[0].name == "0");
  CHECK(cfg.rules[1].name == "1");
}

TEST_CASE("the singular follow key is rejected, follows is the only spelling") {
  CHECK_THROWS_WITH(parseCE("  follow:\n"
                            "    enabled: true\n"
                            "    pool:\n"
                            "      venue_types: [household]\n"),
                    doctest::Contains("unknown field 'follow'"));
}

TEST_CASE("duplicate rule names are rejected") {
  CHECK_THROWS(
      parseCE("  follows:\n"
              "    - name: dup\n"
              "      enabled: true\n"
              "      pool:\n"
              "        venue_types: [household]\n"
              "    - name: dup\n"
              "      enabled: true\n"
              "      pool:\n"
              "        network: friendships\n"));
}

TEST_CASE("a rule name with a slash is rejected (would break its shard path)") {
  CHECK_THROWS(
      parseCE("  follows:\n"
              "    - name: a/b\n"
              "      enabled: true\n"
              "      pool:\n"
              "        venue_types: [household]\n"));
}

// ===========================================================================
// Resolving rules against a world
// ===========================================================================

// Resolve one follow rule against a world and return the error it raised, or
// an empty string when it resolved cleanly.
static std::string resolveError(WorldState& world, const FollowConfig& fc) {
  FollowRulesConfig cfg;
  cfg.rules.push_back(fc);
  try {
    cfg.resolve(world);
  } catch (const std::exception& e) {
    return e.what();
  }
  return "";
}

TEST_CASE("a follow rule resolves with coordinated encounters switched off") {
  // Follows stand apart from encounters, so Config::resolve fills in a rule's
  // world ids even when coordinated_encounters.enabled is false.
  WorldState world = buildHouseholds({{40.f, 3.f}});
  Config config;
  REQUIRE_FALSE(config.coordinated_encounters.enabled);
  FollowConfig rule = criteriaRule(5, 18);
  rule.pool_venue_type_ids.clear();
  config.follows.rules.push_back(rule);
  config.resolve(world);
  CHECK(config.follows.rules[0].pool_venue_type_ids == std::vector<int>{0});
}

TEST_CASE("a follow's encounter_type may name an encounter that is off") {
  // The tag names a config encounter. With encounters switched off its name
  // still enters the registry, so the tag is that encounter's id, not 255.
  WorldState world = buildHouseholds({{40.f, 3.f}});
  Config config;
  REQUIRE_FALSE(config.coordinated_encounters.enabled);
  CoordinatedEncounterDef def;
  def.name = "visits";
  def.proposal_probability = 0.1;
  config.coordinated_encounters.encounters.push_back(def);
  FollowConfig rule = criteriaRule(5, 18);
  rule.encounter_type = "visits";
  config.follows.rules.push_back(rule);
  config.resolve(world);
  CHECK(config.follows.rules[0].encounter_type_id ==
        world.getEncounterTypeIndex("visits"));
}

TEST_CASE("a follow's encounter_type naming no encounter type is rejected") {
  WorldState world = buildHouseholds({{40.f, 3.f}});
  FollowConfig rule = criteriaRule(5, 18);
  rule.encounter_type = "nonesuch";
  CHECK(resolveError(world, rule).find("'nonesuch'") != std::string::npos);
}

TEST_CASE("a criterion this world cannot answer is rejected at resolve") {
  // Each of these would evaluate false for every person, so the rule would
  // quietly bind nobody. Resolve has to throw, and name what it choked on.
  WorldState world = buildHouseholds({{40.f, 3.f}});

  // Positive control: the well-formed rule these three are mutations of
  // resolves cleanly, so a throw below is about the criterion and nothing else.
  CHECK(resolveError(world, criteriaRule(5, 18)) == "");

  FollowConfig unknown_path = criteriaRule(5, 18);
  unknown_path.follower[0].property_path = "aeg";
  CHECK(resolveError(world, unknown_path).find("'aeg'") != std::string::npos);

  FollowConfig missing_property = criteriaRule(5, 18);
  SelectionCriterion needs_care;
  needs_care.property_path = "properties.needs_care";
  needs_care.operator_type = "==";
  needs_care.value = std::string("yes");
  missing_property.follower = {needs_care};
  CHECK(resolveError(world, missing_property).find("needs_care") !=
        std::string::npos);

  FollowConfig bad_operator = criteriaRule(5, 18);
  bad_operator.follower = {ageCrit("=<", 5)};
  CHECK(resolveError(world, bad_operator).find("'=<'") != std::string::npos);

  // The host side is resolved too, not just the follower side.
  FollowConfig bad_host = criteriaRule(5, 18);
  bad_host.host[0].property_path = "properties.rank";
  CHECK(resolveError(world, bad_host).find("rank") != std::string::npos);
}

// ===========================================================================
// Invite distribution parameters
// ===========================================================================

static void loadWithInviteDistribution(const std::string& distribution) {
  ScopedTestFiles files{"invite_distribution_ce"};
  const auto path = files.write("config.yaml",
                                "coordinated_encounters:\n"
                                "  enabled: true\n"
                                "  encounters:\n"
                                "    - name: meet\n"
                                "      network: friends\n"
                                "      trigger_slots: [leisure]\n"
                                "      allowed_venues: [pub]\n"
                                "      proposal_probability: 0.5\n"
                                "      invite_distribution: " +
                                    distribution + "\n");
  auto config = ConfigLoader::loadCoordinatedEncounters(path.string());
  // Switched off, resolve runs only the checks that need no world.
  config.enabled = false;
  WorldState world;
  ContactMatrixConfig matrices;
  config.resolve(world, matrices, ScheduleConfig{});
}

TEST_CASE(
    "invite distribution parameters are checked when encounters resolve") {
  CHECK_NOTHROW(loadWithInviteDistribution("{type: poisson, mean: 1.5}"));
  CHECK_NOTHROW(loadWithInviteDistribution("{type: binomial, p: 1.0}"));
  CHECK_NOTHROW(loadWithInviteDistribution("{type: fixed, count: 0}"));
  CHECK_THROWS_WITH(loadWithInviteDistribution("{type: poisson, mean: 501}"),
                    doctest::Contains("'meet' mean must be in [0, 500"));
  CHECK_THROWS_WITH(loadWithInviteDistribution("{type: poisson, mean: -1}"),
                    doctest::Contains("mean must be"));
  CHECK_THROWS_WITH(loadWithInviteDistribution("{type: binomial, p: 1.2}"),
                    doctest::Contains("p must be in [0, 1]"));
  CHECK_THROWS_WITH(loadWithInviteDistribution("{type: fixed, count: -2}"),
                    doctest::Contains("count must be 0 or more"));
}

// ===========================================================================
// Pools: venue choice and settings
// ===========================================================================

TEST_CASE("venue choice all feeds the pool from every shared venue") {
  // Person 0 is in venues 0 and 1; person 2 is in both.
  WorldState world = buildSharedVenues({30.f, 30.f, 30.f, 30.f, 30.f},
                                       {{0, 1, 2}, {0, 2, 3}, {4}});
  FollowConfig fc = venueRule(FollowPool::VenueChoice::All);
  auto venues = follow_detail::poolVenues(world, fc, 1, world.people[0], 0);
  CHECK(venues == std::vector<VenueId>{0, 1});
}

TEST_CASE("venue choice lowest_id feeds the pool from the lowest-id venue") {
  WorldState world =
      buildSharedVenues({30.f, 30.f, 30.f, 30.f}, {{0, 1}, {0, 2}, {0, 3}});
  FollowConfig fc = venueRule(FollowPool::VenueChoice::LowestId);
  auto venues = follow_detail::poolVenues(world, fc, 1, world.people[0], 0);
  CHECK(venues == std::vector<VenueId>{0});
}

TEST_CASE("venue choice random holds its draw and uses every venue overall") {
  // 200 people, each in venues 0 and 1.
  std::vector<PersonId> everyone;
  for (PersonId i = 0; i < 200; ++i) everyone.push_back(i);
  WorldState world =
      buildSharedVenues(std::vector<float>(200, 30.f), {everyone, everyone});
  FollowConfig fc = venueRule(FollowPool::VenueChoice::Random);

  int in_zero = 0, changed_by_day = 0;
  for (const Person& p : world.people) {
    auto a = follow_detail::poolVenues(world, fc, 7, p, 0);
    auto again = follow_detail::poolVenues(world, fc, 7, p, 0);
    auto other_day = follow_detail::poolVenues(world, fc, 7, p, 3);
    REQUIRE(a.size() == 1);
    CHECK(a == again);  // the same key gives the same venue
    if (a[0] == 0) ++in_zero;
    if (a != other_day) ++changed_by_day;
  }
  CHECK(in_zero > 60);  // both venues get drawn, roughly half each
  CHECK(in_zero < 140);
  CHECK(changed_by_day > 0);  // a different key day re-draws
}

TEST_CASE("pool settings that cannot mean anything are rejected at resolve") {
  WorldState world = buildHouseholds({{40.f, 3.f}});

  FollowConfig neither = criteriaRule(5, 18);
  neither.pool.venue_types.clear();
  CHECK(resolveError(world, neither).find("exactly one source") !=
        std::string::npos);

  FollowConfig both = criteriaRule(5, 18);
  both.pool.network = "friendships";
  CHECK(resolveError(world, both).find("exactly one source") !=
        std::string::npos);

  FollowConfig unknown_type = criteriaRule(5, 18);
  unknown_type.pool.venue_types = {"nowhere"};
  CHECK(resolveError(world, unknown_type).find("'nowhere'") !=
        std::string::npos);

  FollowConfig network_choice;
  network_choice.enabled = true;
  network_choice.name = "net";
  network_choice.pool.network = "friendships";
  network_choice.pool.venue_choice = FollowPool::VenueChoice::All;
  CHECK(resolveError(world, network_choice).find("venue_choice") !=
        std::string::npos);

  FollowConfig zero_cap = criteriaRule(5, 18);
  zero_cap.max_followers = 0;
  CHECK(resolveError(world, zero_cap).find("at least 1") != std::string::npos);
}

TEST_CASE("the pool block rejects keys it does not know and bad venue_choice") {
  CHECK_THROWS(
      parseCE("  follows:\n"
              "    - name: a\n"
              "      pool:\n"
              "        venue_type: household\n"));  // singular: a typo
  CHECK_THROWS(
      parseCE("  follows:\n"
              "    - name: a\n"
              "      pool:\n"
              "        venue_types: [household]\n"
              "        venue_choice: first\n"));
  CHECK_THROWS(
      parseCE("  follows:\n"
              "    - name: a\n"
              "      pool_venue_type: household\n"));  // the old key is gone
  auto cfg = parseCE(
      "  follows:\n"
      "    - name: a\n"
      "      pool:\n"
      "        venue_types: [household]\n"
      "        venue_choice: lowest_id\n"
      "      max_followers: 3\n");
  CHECK(cfg.rules[0].pool.venue_choice == FollowPool::VenueChoice::LowestId);
  CHECK(cfg.rules[0].max_followers.value() == 3);
}

TEST_CASE("a network rule may set host eligibility and a cap") {
  WorldState world = buildHouseholds({{5.f, 8.f, 40.f}});
  TestWorldFactory::addNetwork(world, "friends", {{0, 1}, {0, 2}});
  FollowConfig fc = networkRule(world, 10);
  fc.max_followers = 2;
  CHECK(resolveError(world, fc) == "");
}
