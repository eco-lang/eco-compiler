//===- EcoUnitPlanTest.cpp - Module-aligned unit planning -----------------===//
//
// A standalone test of runtime/src/codegen/EcoUnitPlan: unit membership is a
// pure function of the symbols, their metadata, references and sizes. It
// does not depend on module order, an edit inside one unit does not move the
// definitions of any other, followers and the link unit behave as the header
// says, oversized units split by owner, and the legacy name policy reads the
// same modules the PR #32 split did.
//
// Usage: eco-unit-plan-test. Exits 0 when every case passes.
//
//===----------------------------------------------------------------------===//
#include "EcoUnitPlan.h"

#include "llvm/Support/raw_ostream.h"

#include <rapidcheck.h>

#include <algorithm>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace eco::units;

namespace {

int g_failures = 0;
std::string g_current;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            llvm::errs() << "  FAIL " << g_current << ": " #cond " ("        \
                         << __FILE__ << ":" << __LINE__ << ")\n";              \
        }                                                                      \
    } while (0)

/**
 * A small module description: symbols and named edges.
 */
struct Fixture {
    std::vector<SymbolFacts> symbols;
    std::vector<std::pair<std::string, std::string>> edges; // from, to
    std::vector<std::string> extraRoots;
    bool nonSymbolOps = false;

    void def(const std::string &name, const std::string &unit = "",
             uint64_t cost = 10, const std::string &owner = "") {
        SymbolFacts f;
        f.name = name;
        f.isDef = true;
        f.isFunc = true;
        f.unitId = unit;
        f.ownerKey = owner;
        f.cost = cost;
        symbols.push_back(f);
    }
    void decl(const std::string &name) {
        SymbolFacts f;
        f.name = name;
        f.isFunc = true;
        symbols.push_back(f);
    }
    void edge(const std::string &a, const std::string &b) { edges.push_back({a, b}); }

    PlanInput input() const {
        std::map<std::string, uint32_t> idx;
        for (uint32_t i = 0; i < symbols.size(); ++i)
            idx[symbols[i].name] = i;
        PlanInput in;
        in.symbols = symbols;
        std::vector<std::set<uint32_t>> out(symbols.size());
        for (auto &[a, b] : edges)
            out[idx.at(a)].insert(idx.at(b));
        in.outBegin.push_back(0);
        for (auto &s : out) {
            for (uint32_t t : s)
                in.outTarget.push_back(t);
            in.outBegin.push_back((uint32_t)in.outTarget.size());
        }
        for (auto &r : extraRoots)
            in.extraRoots.push_back(idx.at(r));
        in.hasNonSymbolOps = nonSymbolOps;
        return in;
    }

    // Plans and returns each definition's unit id by name.
    std::map<std::string, std::string> plan() const {
        UnitPlan p = planUnits(input());
        std::map<std::string, std::string> out;
        for (size_t i = 0; i < symbols.size(); ++i)
            if (p.unitOf[i] >= 0)
                out[symbols[i].name] = p.unitIds[p.unitOf[i]];
        return out;
    }
};

void testLegacyNames() {
    CHECK(legacyUnitOfSymbol("Main_update_$_12") == "eco.units.legacy:Main");
    CHECK(legacyUnitOfSymbol("Json_Decode_field_$_3") ==
          "eco.units.legacy:Json.Decode");
    CHECK(legacyUnitOfSymbol("Result_Err_$_7") == "eco.units.legacy:Result");
    CHECK(legacyUnitOfSymbol("__closure_sat_Basics_always_$_445_n1") ==
          "eco.units.legacy:Basics");
    CHECK(legacyUnitOfSymbol("__closure_wrapper_typed_List_map_$_9$cap") ==
          "eco.units.legacy:List");
    CHECK(legacyUnitOfSymbol("__eco_caf$Main_config_$_2") ==
          "eco.units.legacy:Main");
    CHECK(legacyUnitOfSymbol("Main_lambda_103").empty());
    CHECK(legacyUnitOfSymbol("_tail_go_4745").empty());
    CHECK(legacyUnitOfSymbol("main").empty());
    CHECK(legacyUnitOfSymbol("__eco_init_globals").empty());
    CHECK(legacyUnitOfSymbol("accessor_name_$_1").empty());
    CHECK(legacyOwnerKey("__closure_sat_Basics_always_$_445_n1") ==
          "Basics_always");
    CHECK(legacyOwnerKey("Main_update_$_12$cap") == "Main_update");
    CHECK(legacyOwnerKey("_tail_go_4745") == "_tail_go_4745");
}

void testFollowersAndLinkUnit() {
    Fixture f;
    f.def("main");
    f.def("__eco_init_globals");
    f.def("a1", "A");
    f.def("b1", "B");
    f.def("onlyA");      // referred to by A only
    f.def("shared");     // by A and B
    f.def("cycle1");     // cycle referred to by A only
    f.def("cycle2");
    f.def("chain");      // referred to by onlyA only
    f.def("orphanLoop"); // referred to only by itself: an entry point
    f.decl("kernel_fn");
    f.edge("main", "__eco_init_globals");
    f.edge("main", "a1");
    f.edge("a1", "onlyA");
    f.edge("a1", "shared");
    f.edge("b1", "shared");
    f.edge("a1", "cycle1");
    f.edge("cycle1", "cycle2");
    f.edge("cycle2", "cycle1");
    f.edge("onlyA", "chain");
    f.edge("orphanLoop", "orphanLoop");
    f.edge("a1", "kernel_fn");
    auto p = f.plan();
    CHECK(p["main"] == kLinkUnitId);
    CHECK(p["__eco_init_globals"] == kLinkUnitId);
    CHECK(p["a1"] == "A");
    CHECK(p["b1"] == "B");
    CHECK(p["onlyA"] == "A");
    CHECK(p["chain"] == "A");
    CHECK(p["shared"] == kLinkUnitId);
    CHECK(p["cycle1"] == "A");
    CHECK(p["cycle2"] == "A");
    CHECK(p["orphanLoop"] == kLinkUnitId);
    CHECK(p.count("kernel_fn") == 0);
    UnitPlan up = planUnits(f.input());
    CHECK(std::string(up.policy) == kPolicyMetadata);
    CHECK(up.linkUnit >= 0 && up.unitIds[up.linkUnit] == kLinkUnitId);
    CHECK(std::is_sorted(up.unitIds.begin(), up.unitIds.end()));
}

void testNonSymbolOpsForceLinkUnit() {
    Fixture f;
    f.def("a1", "A");
    f.def("rootedHelper");
    f.edge("a1", "rootedHelper");
    f.extraRoots.push_back("rootedHelper");
    f.nonSymbolOps = true;
    UnitPlan up = planUnits(f.input());
    CHECK(up.linkUnit >= 0);
    auto p = f.plan();
    // Referred to by a unit and by the link unit's operations: shared.
    CHECK(p["rootedHelper"] == kLinkUnitId);
}

void testMetadataModeIgnoresNames() {
    Fixture f;
    f.def("eco_spec_aaaa", "A");
    f.def("Main_foo_$_1"); // a legacy-looking name without metadata
    f.edge("eco_spec_aaaa", "Main_foo_$_1");
    auto p = f.plan();
    CHECK(p["Main_foo_$_1"] == "A");
    Fixture g; // the same without metadata reads the name
    g.def("Other_bar_$_2");
    g.def("Main_foo_$_1");
    g.edge("Other_bar_$_2", "Main_foo_$_1");
    auto q = g.plan();
    CHECK(q["Main_foo_$_1"] == "eco.units.legacy:Main");
    CHECK(std::string(planUnits(g.input()).policy) == kPolicyLegacy);
}

void testSplitByOwner() {
    Fixture f;
    // 40 definitions of 500 ops: 20000 ops, so ceil(20000 / 4096) = 5.
    for (int d = 0; d < 20; ++d)
        for (int s = 0; s < 2; ++s)
            f.def("u_d" + std::to_string(d) + "_s" + std::to_string(s), "U",
                  500, "owner" + std::to_string(d));
    f.def("small", "S", 100);
    f.def("helper"); // follows owner3's spec
    f.edge("u_d3_s0", "helper");
    auto p = f.plan();
    std::set<std::string> subUnits;
    for (auto &[name, unit] : p)
        if (name.rfind("u_", 0) == 0)
            subUnits.insert(unit);
    CHECK(subUnits.size() >= 2 && subUnits.size() <= 5);
    for (auto &u : subUnits)
        CHECK(u.rfind("U#", 0) == 0 && u.size() > 4 &&
              u.substr(u.size() - 2) == "/5");
    for (int d = 0; d < 20; ++d) {
        std::string d0 = "u_d" + std::to_string(d) + "_s0";
        std::string d1 = "u_d" + std::to_string(d) + "_s1";
        CHECK(p[d0] == p[d1]);
    }
    CHECK(p["helper"] == p["u_d3_s0"]);
    CHECK(p["small"] == "S");
}

// ========== Properties ==========

// A random module in metadata mode over units A-D, as a fixture.
Fixture randomFixture(std::mt19937 &rng, int n) {
    Fixture f;
    const char *units[] = {"", "", "A", "B", "C", "D"};
    for (int i = 0; i < n; ++i) {
        std::string name = "s" + std::to_string(i);
        if (rng() % 10 == 0) {
            f.decl(name);
            continue;
        }
        std::string u = units[rng() % 6];
        f.def(name, u, 1 + rng() % 3000,
              u.empty() ? "" : "o" + std::to_string(rng() % 6));
    }
    for (int i = 0; i < n; ++i)
        if (f.symbols[i].isDef)
            for (int k = rng() % 4; k > 0; --k)
                f.edge(f.symbols[i].name, "s" + std::to_string(rng() % n));
    return f;
}

void testOrderIndependence() {
    bool ok = rc::check("unit membership does not depend on module order",
                        [](uint32_t seed, uint8_t size) {
                            std::mt19937 rng(seed);
                            int n = 1 + size % 60;
                            Fixture f = randomFixture(rng, n);
                            auto before = f.plan();
                            Fixture g = f;
                            std::shuffle(g.symbols.begin(), g.symbols.end(), rng);
                            std::shuffle(g.edges.begin(), g.edges.end(), rng);
                            RC_ASSERT(g.plan() == before);
                        });
    CHECK(ok);
}

// Adding a definition to unit A, referring only to A's own definitions, moves
// no definition of any other unit.
void testEditLocality() {
    bool ok = rc::check(
        "an edit inside one unit moves no other unit's definitions",
        [](uint32_t seed, uint8_t size, uint16_t addCost) {
            std::mt19937 rng(seed);
            int n = 1 + size % 60;
            Fixture f = randomFixture(rng, n);
            auto before = f.plan();
            Fixture g = f;
            g.def("added", "A", 1 + addCost % 9000, "newOwner");
            for (auto &s : f.symbols)
                if (s.isDef && s.unitId == "A" && rng() % 2)
                    g.edge("added", s.name);
            for (auto &s : f.symbols)
                if (s.isDef && s.unitId == "A" && rng() % 3 == 0)
                    g.edge(s.name, "added");
            auto after = g.plan();
            auto baseOf = [](const std::string &u) {
                return u.substr(0, u.find('#'));
            };
            for (auto &[name, unit] : before)
                if (baseOf(unit) != "A")
                    RC_ASSERT(after.at(name) == unit);
        });
    CHECK(ok);
}

} // namespace

int main() {
    struct Case {
        const char *name;
        void (*run)();
    };
    const Case cases[] = {
        {"legacy names", testLegacyNames},
        {"followers and the link unit", testFollowersAndLinkUnit},
        {"non-symbol ops force the link unit", testNonSymbolOpsForceLinkUnit},
        {"metadata mode ignores names", testMetadataModeIgnoresNames},
        {"split by owner", testSplitByOwner},
        {"order independence", testOrderIndependence},
        {"edit locality", testEditLocality},
    };
    for (const Case &c : cases) {
        g_current = c.name;
        int before = g_failures;
        c.run();
        llvm::outs() << (g_failures == before ? "  ok   " : "  FAIL ") << c.name
                     << "\n";
        llvm::outs().flush();
    }
    if (g_failures) {
        llvm::outs() << "eco-unit-plan-test: " << g_failures << " check(s) failed\n";
        return 1;
    }
    llvm::outs() << "eco-unit-plan-test: all passed\n";
    return 0;
}
