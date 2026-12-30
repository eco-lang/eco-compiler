//===- EcoUnitProfile.cpp - Call-target counts and the feedback from them -===//

#include "EcoUnitProfile.h"

#include "CodeSlab.h"

#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/Process.h"

#include <algorithm>
#include <atomic>

namespace eco::jit {

uint64_t profileArenaBytes(uint64_t slabBytes, uint64_t page) {
    uint64_t bytes = std::min(kTierProfileArenaBytes, slabBytes / 16);
    bytes = bytes / page * page;
    const uint64_t sink = 8ull * eco::kTierProfileUnitWordsMax;
    return bytes >= sink + page ? bytes : 0;
}

std::unique_ptr<ProfileArena> ProfileArena::create(CodeSlab &slab, uint64_t bytes,
                                                   std::string &error) {
    llvm::sys::MemoryBlock block = slab.allocate(bytes);
    if (!block.base()) {
        error = slab.exhaustedMessage(bytes);
        return nullptr;
    }
    std::unique_ptr<ProfileArena> a(new ProfileArena());
    a->base_ = reinterpret_cast<uint64_t>(block.base());
    a->bytes_ = bytes;
    a->next_ = a->base_ + 8ull * eco::kTierProfileUnitWordsMax;   // after the sink
    return a;
}

uint64_t ProfileArena::allocate(uint32_t words) {
    const uint64_t need = 8ull * words;
    if (words == 0 || need > base_ + bytes_ - next_)
        return 0;
    const uint64_t at = next_;
    next_ += need;
    return at;
}

std::vector<uint64_t> snapshotProfile(uint64_t block, uint32_t words) {
    std::vector<uint64_t> out(words);
    auto *p = reinterpret_cast<uint64_t *>(block);
    for (uint32_t k = 0; k < words; ++k)
        out[k] = std::atomic_ref<uint64_t>(p[k]).load(std::memory_order_relaxed);
    return out;
}

void DescriptorNames::seal() {
    std::sort(byAddress.begin(), byAddress.end());
}

const std::string *DescriptorNames::find(uint64_t address) const {
    auto it = std::lower_bound(byAddress.begin(), byAddress.end(), address,
                               [](const std::pair<uint64_t, std::string> &e, uint64_t a) { return e.first < a; });
    return it != byAddress.end() && it->first == address ? &it->second : nullptr;
}

namespace {

/// Returns the descriptor symbols of the arms of `site`, in order, by the rules of
/// `quantiseProfile`. Sets `fed` to whether the site has enough counted calls to be
/// given arms, which can be true although the result is empty.
std::vector<std::string> siteArms(const ProfileSite &site, const std::vector<uint64_t> &words,
                                  uint64_t minSamples, const DescriptorNames *names, bool &fed) {
    fed = false;
    std::vector<std::string> out;
    const size_t w = (size_t)site.word;
    if (site.lost || site.word < 0 || w + kProfileSiteWords > words.size())
        return out;
    // The site's words from 2 on are pairs of a descriptor and its count, and word 10
    // counts the calls whose target got no pair.
    uint64_t total = words[w + 10];
    for (uint32_t e = 0; e < kProfileSiteEntries; ++e)
        total += words[w + 3 + 2 * e];
    if (total == 0 || (minSamples > 0 && total < minSamples))
        return out;
    fed = true;
    if (!names)
        return out;
    // A target that may become an arm. `name` points into `names`.
    struct Cand {
        const std::string *name;
        uint64_t count;
    };
    std::vector<Cand> cands;
    for (uint32_t e = 0; e < kProfileSiteEntries; ++e) {
        const uint64_t d = words[w + 2 + 2 * e], c = words[w + 3 + 2 * e];
        const std::string *n = d ? names->find(d) : nullptr;
        if (!n || c == 0)
            continue;
        if (minSamples > 0 && c * 100 <= total * kTierArmShareMin)
            continue;
        cands.push_back({n, c});
    }
    // Candidates at or below half of the total are not ordered by count: near-equal
    // counts could change places from run to run, and with them the digest that is
    // part of the cache key.
    std::sort(cands.begin(), cands.end(), [&](const Cand &a, const Cand &b) {
        const bool ma = a.count * 2 > total, mb = b.count * 2 > total;
        if (ma != mb)
            return ma;
        return *a.name < *b.name;
    });
    for (const Cand &c : cands) {
        if (out.size() == kTierArmsMax)
            break;
        out.push_back(*c.name);
    }
    return out;
}

} // namespace

std::shared_ptr<const UnitFeedback> quantiseProfile(const ProfileLayout &layout,
                                                    const std::vector<uint64_t> &words,
                                                    uint64_t minSamples, ProfileStats *stats,
                                                    const DescriptorNames *names) {
    ProfileStats s;
    auto fb = std::make_shared<UnitFeedback>();
    for (const ProfileFunction &f : layout.functions) {
        ++s.functions;
        FeedbackFunction ff;
        ff.member = f.member;
        ff.hash = f.hash;
        for (const ProfileSite &site : f.sites) {
            if (site.lost || site.word < 0)
                continue;
            ++s.sites;
            bool fed = false;
            std::vector<std::string> arms = siteArms(site, words, minSamples, names, fed);
            s.sitesFed += fed;
            if (arms.empty())
                continue;
            ++s.sitesArmed;
            s.arms += (uint32_t)arms.size();
            FeedbackSite fs;
            fs.ordinal = site.ordinal;
            fs.n = site.n;
            fs.descs = std::move(arms);
            ff.sites.push_back(std::move(fs));
        }
        if (ff.sites.empty())
            continue;
        fb->text += "m " + std::to_string(ff.member) + " " + ff.hash + "\n";
        for (const FeedbackSite &site : ff.sites) {
            fb->text += "s " + std::to_string(site.ordinal);
            for (const std::string &d : site.descs)
                fb->text += " " + d;
            fb->text += "\n";
        }
        fb->functions.push_back(std::move(ff));
    }
    if (stats)
        *stats = s;
    if (fb->functions.empty())
        return nullptr;
    auto d = llvm::BLAKE3::hash(llvm::ArrayRef<uint8_t>(
        reinterpret_cast<const uint8_t *>(fb->text.data()), fb->text.size()));
    static const char hex[] = "0123456789abcdef";
    for (uint8_t byte : d) {
        fb->digest += hex[byte >> 4];
        fb->digest += hex[byte & 15];
    }
    return fb;
}

} // namespace eco::jit
