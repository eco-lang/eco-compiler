//===- EcoUnitPlan.cpp - Module-aligned backend units for EcoSplit --------===//
//
// See EcoUnitPlan.h.
//
//===----------------------------------------------------------------------===//
#include "EcoUnitPlan.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/SHA256.h"

#include <algorithm>
#include <map>

using llvm::StringRef;

namespace eco::units {

uint64_t fnv1a64(StringRef s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

uint32_t jumpHash(uint64_t key, uint32_t buckets) {
    int64_t b = -1, j = 0;
    while (j < static_cast<int64_t>(buckets)) {
        b = j;
        key = key * 2862933555777941757ULL + 1;
        j = static_cast<int64_t>(
            static_cast<double>(b + 1) *
            (static_cast<double>(1LL << 31) /
             static_cast<double>((key >> 33) + 1)));
    }
    return static_cast<uint32_t>(b);
}

std::string unitModuleName(StringRef unitId) {
    llvm::SHA256 h;
    h.update(unitId);
    return "eco-unit-" + llvm::toHex(h.final(), /*LowerCase=*/true).substr(0, 16);
}

namespace {

// The prefixes the backend puts in front of a definition's name when it
// synthesizes a helper for it.
constexpr const char *kHelperPrefixes[] = {"__closure_sat_",
                                           "__closure_wrapper_typed_",
                                           "__eco_caf$"};

StringRef stripHelperPrefix(StringRef name) {
    for (const char *p : kHelperPrefixes)
        if (name.consume_front(p))
            break;
    return name;
}

bool isCapitalized(StringRef t) { return !t.empty() && t[0] >= 'A' && t[0] <= 'Z'; }

} // namespace

// Names have the shape `<Module_Segments>_<name>_$_<specId>[suffix]`: module
// segments are capitalized and Elm value names are not, and a name whose
// segments are all capitalized is a constructor function, whose last segment
// is the constructor. Anything else (lambdas named after the entry module,
// local tails, wrappers, runtime symbols) gives no module.
std::string legacyUnitOfSymbol(StringRef name) {
    StringRef s = stripHelperPrefix(name);
    size_t d = s.find("_$_");
    if (d == StringRef::npos)
        return "";
    StringRef base = s.substr(0, d);
    if (base.empty() || base.starts_with("_") || base.starts_with("accessor_"))
        return "";
    llvm::SmallVector<StringRef, 8> toks;
    base.split(toks, '_', -1, /*KeepEmpty=*/true);
    size_t k = 0;
    while (k < toks.size() && isCapitalized(toks[k]))
        ++k;
    if (k == toks.size())
        --k;
    if (k == 0)
        return "";
    std::string mod = kLegacyUnitPrefix;
    for (size_t i = 0; i < k; ++i) {
        if (i)
            mod += '.';
        mod += toks[i].str();
    }
    return mod;
}

std::string legacyOwnerKey(StringRef name) {
    StringRef s = stripHelperPrefix(name);
    size_t d = s.find("_$_");
    return (d == StringRef::npos ? s : s.substr(0, d)).str();
}

UnitPlan planUnits(const PlanInput &in) {
    const size_t n = in.symbols.size();
    UnitPlan plan;
    bool anyMetadata = false;
    for (const auto &s : in.symbols)
        if (s.isDef && !s.unitId.empty())
            anyMetadata = true;
    plan.policy = anyMetadata ? kPolicyMetadata : kPolicyLegacy;

    // Interned unit and owner names; unit 0 is the link unit.
    std::vector<std::string> unitNames = {kLinkUnitId};
    llvm::StringMap<int> unitIndex;
    unitIndex[kLinkUnitId] = 0;
    auto internUnit = [&](const std::string &u) {
        auto [it, fresh] = unitIndex.try_emplace(u, (int)unitNames.size());
        if (fresh)
            unitNames.push_back(u);
        return it->second;
    };
    std::vector<std::string> ownerNames;
    llvm::StringMap<int> ownerIndex;
    auto internOwner = [&](const std::string &o) {
        auto [it, fresh] = ownerIndex.try_emplace(o, (int)ownerNames.size());
        if (fresh)
            ownerNames.push_back(o);
        return it->second;
    };

    constexpr int kUnresolved = -1;
    std::vector<int> unit(n, kUnresolved), owner(n, kUnresolved);
    for (size_t i = 0; i < n; ++i) {
        const SymbolFacts &s = in.symbols[i];
        if (!s.isDef)
            continue;
        std::string u =
            anyMetadata ? s.unitId : legacyUnitOfSymbol(s.name);
        if (u.empty())
            continue;
        unit[i] = internUnit(u);
        owner[i] = internOwner(
            anyMetadata ? (s.ownerKey.empty() ? s.name : s.ownerKey)
                        : legacyOwnerKey(s.name));
    }

    // Referrers, as in-edges from definitions other than the target itself.
    std::vector<uint32_t> inBegin(n + 1, 0), inSource;
    for (size_t i = 0; i < n; ++i)
        if (in.symbols[i].isDef)
            for (uint32_t e = in.outBegin[i]; e < in.outBegin[i + 1]; ++e)
                if (in.outTarget[e] != i)
                    ++inBegin[in.outTarget[e] + 1];
    for (size_t i = 0; i < n; ++i)
        inBegin[i + 1] += inBegin[i];
    inSource.resize(inBegin[n]);
    {
        std::vector<uint32_t> fill(inBegin.begin(), inBegin.end() - 1);
        for (size_t i = 0; i < n; ++i)
            if (in.symbols[i].isDef)
                for (uint32_t e = in.outBegin[i]; e < in.outBegin[i + 1]; ++e)
                    if (in.outTarget[e] != i)
                        inSource[fill[in.outTarget[e]]++] = (uint32_t)i;
    }
    std::vector<char> rootedByLink(n, 0);
    for (uint32_t t : in.extraRoots)
        if (t < n)
            rootedByLink[t] = 1;

    // Followers. A strict round places a follower only when every referrer is
    // placed; when strict rounds stall (cycles), a relaxed round places it by
    // its placed referrers alone. Both read only the previous state.
    auto round = [&](bool relaxed) {
        std::vector<int> nextUnit = unit, nextOwner = owner;
        bool progress = false;
        for (size_t t = 0; t < n; ++t) {
            if (!in.symbols[t].isDef || unit[t] != kUnresolved)
                continue;
            int u = rootedByLink[t] ? 0 : kUnresolved;
            int o = kUnresolved;
            bool agree = true, allPlaced = true, any = rootedByLink[t] != 0;
            bool ownersAgree = !rootedByLink[t];
            for (uint32_t e = inBegin[t]; e < inBegin[t + 1]; ++e) {
                uint32_t r = inSource[e];
                if (unit[r] == kUnresolved) {
                    allPlaced = false;
                    continue;
                }
                if (!any) {
                    u = unit[r];
                    o = owner[r];
                    any = true;
                    continue;
                }
                if (unit[r] != u)
                    agree = false;
                if (owner[r] != o)
                    ownersAgree = false;
            }
            if (!any) {
                // Nothing refers to it: an entry point, so the link unit.
                if (inBegin[t] == inBegin[t + 1]) {
                    nextUnit[t] = 0;
                    nextOwner[t] = internOwner(in.symbols[t].name);
                    progress = true;
                }
                continue;
            }
            if (!allPlaced && !relaxed)
                continue;
            nextUnit[t] = agree ? u : 0;
            nextOwner[t] = agree && ownersAgree && o != kUnresolved
                               ? o
                               : internOwner(in.symbols[t].name);
            progress = true;
        }
        unit = std::move(nextUnit);
        owner = std::move(nextOwner);
        return progress;
    };
    for (;;) {
        while (round(false)) {
        }
        if (!round(true))
            break;
    }
    for (size_t t = 0; t < n; ++t)
        if (in.symbols[t].isDef && unit[t] == kUnresolved) {
            unit[t] = 0;
            owner[t] = internOwner(in.symbols[t].name);
        }

    // Split oversized units by owner.
    std::vector<uint64_t> cost(unitNames.size(), 0);
    for (size_t i = 0; i < n; ++i)
        if (in.symbols[i].isDef && in.symbols[i].isFunc)
            cost[unit[i]] += in.symbols[i].cost;
    std::vector<std::string> finalName(n);
    bool linkUsed = in.hasNonSymbolOps;
    for (size_t i = 0; i < n; ++i) {
        if (!in.symbols[i].isDef)
            continue;
        int u = unit[i];
        if (u == 0) {
            linkUsed = true;
            finalName[i] = kLinkUnitId;
            continue;
        }
        if (cost[u] <= kSplitAboveOps) {
            finalName[i] = unitNames[u];
            continue;
        }
        uint32_t buckets =
            static_cast<uint32_t>((cost[u] + kSubUnitOps - 1) / kSubUnitOps);
        uint32_t b = jumpHash(fnv1a64(ownerNames[owner[i]]), buckets);
        finalName[i] = unitNames[u] + "#" + std::to_string(b) + "/" +
                       std::to_string(buckets);
    }

    std::map<std::string, int> ids;
    for (size_t i = 0; i < n; ++i)
        if (in.symbols[i].isDef)
            ids.emplace(finalName[i], 0);
    if (linkUsed)
        ids.emplace(kLinkUnitId, 0);
    int k = 0;
    for (auto &kv : ids) {
        kv.second = k++;
        plan.unitIds.push_back(kv.first);
    }
    plan.unitOf.assign(n, -1);
    for (size_t i = 0; i < n; ++i)
        if (in.symbols[i].isDef)
            plan.unitOf[i] = ids[finalName[i]];
    if (linkUsed)
        plan.linkUnit = ids[kLinkUnitId];
    return plan;
}

} // namespace eco::units
