#include "policy_probe.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace ktc::energy;

namespace {
class Fixture {
public:
    const fs::path root;
    Fixture() : root(tempRoot()) {
        put("online", "0-1,4,8-9");
        put("amd_pstate/status", "active");
        put("cpufreq/boost", "1");
        add(0, "0 1");
        add(4, "4");
        add(10, "8 9");
        put("cpufreq/policy7-extra/affected_cpus", "7");
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void put(const fs::path& rel, const std::string& value) const {
        fs::create_directories((root / rel).parent_path());
        std::ofstream f;
        f.exceptions(std::ios::failbit | std::ios::badbit);
        f.open(root / rel);
        f << value << '\n';
    }
    void add(unsigned id, const std::string& cpus) const {
        const auto p = fs::path("cpufreq") / ("policy" + std::to_string(id));
        put(p / "affected_cpus", cpus);
        put(p / "scaling_driver", "amd-pstate-epp");
        put(p / "scaling_governor", "powersave");
        put(p / "energy_performance_preference", "performance");
        put(p / "boost", "1");
        put(p / "scaling_min_freq", "400000");
        put(p / "scaling_max_freq", "5400000");
        put(p / "cpuinfo_max_freq", "5400000");
    }
private:
    static fs::path tempRoot() {
        std::string pattern = (fs::temp_directory_path() / "ktc-energy-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("mkdtemp failed");
        return pattern;
    }
};

int passed = 0;
void check(bool success, const char* name) {
    if (!success) throw std::runtime_error(name);
    ++passed;
    std::cout << "PASS  " << name << '\n';
}

void topology() {
    Fixture f;
    const auto a = sample(f.root);
    check(a.coverage == Coverage::complete && a.policies.size() == 3 &&
          a.policies[1].id == 4 && a.policies[2].id == 10, "sparse policy IDs and numeric order");
    check(a.policies[2].onlineMembers.value == CPUs{8, 9} &&
          a.online.value == CPUs{0, 1, 4, 8, 9}, "shared policies and disjoint online ranges");
    check(a.amdMode.value == "active" && a.globalBoost.value == true &&
          a.policies[0].governor.value == "powersave" &&
          a.policies[0].epp.value == "performance", "independent governor and EPP readings");
    f.put("cpufreq/policy4/boost", "0");
    f.put("cpufreq/policy4/energy_performance_preference", "0");
    const auto b = sample(f.root);
    check(b.policies[1].boost.value == false && b.globalBoost.value == true &&
          b.policies[1].epp.value == "0", "per-policy boost, global boost and numeric EPP");
    const auto common = compareCaps(a, b);
    check(common.complete() && common.changes.empty(), "no false cap event on EPP change");
    f.put("cpufreq/policy4/scaling_max_freq", "4200000");
    const auto c = sample(f.root);
    const auto diff = compareCaps(b, c);
    check(diff.complete() && diff.changes.size() == 1 && diff.changes[0].policyId == 4 &&
          diff.changes[0].previous == 5400000 && diff.changes[0].current == 4200000,
          "isolated cap change outside CPU0 in kHz");
    check(!compareCaps(c, a).sameTopology, "reject reversed sample order");
    f.add(7, "");
    const auto d = sample(f.root);
    check(d.coverage == Coverage::complete && !compareCaps(c, d).complete(),
          "inactive policy tolerated, reset after changed policy list");
    f.put("cpufreq/policy10/affected_cpus", "8");
    const auto e = sample(f.root);
    check(e.coverage == Coverage::partial && !compareCaps(d, e).complete(), "online CPU missing");
    f.put("online", "0-1,4,8");
    const auto g = sample(f.root);
    check(g.coverage == Coverage::complete && !compareCaps(d, g).complete(), "offline CPU invalidates baseline");
    f.put("cpufreq/policy4/affected_cpus", "1 4");
    check(sample(f.root).coverage == Coverage::partial, "overlapping policies");
    f.put("cpufreq/policy4/affected_cpus", "4   8");
    f.put("cpufreq/policy10/affected_cpus", "");
    const auto h = sample(f.root);
    check(h.coverage == Coverage::complete && !compareCaps(g, h).sameTopology,
          "regrouped policies on same online mask");
}

void missingAttributes() {
    Fixture f;
    const auto a = sample(f.root);
    fs::remove(f.root / "cpufreq/policy0/energy_performance_preference");
    fs::remove(f.root / "cpufreq/policy4/boost");
    fs::remove(f.root / "amd_pstate/status");
    f.put("cpufreq/policy10/scaling_max_freq", "4800000");
    f.put("cpufreq/policy4/scaling_max_freq", "3200000 kHz");
    const auto b = sample(f.root);
    check(!b.policies[0].epp.value && b.policies[0].epp.error == std::errc::no_such_file_or_directory &&
          !b.policies[1].boost.value && !b.amdMode.value, "unavailable fields are not zero");
    const auto diff = compareCaps(a, b);
    check(diff.sameTopology && !diff.complete() && diff.unknown == CPUs{4} &&
          diff.changes.size() == 1 && diff.changes[0].policyId == 10,
          "valid change retained next to malformed frequency");
    f.put("cpufreq/policy4/scaling_max_freq", "180000");
    check(compareCaps(a, sample(f.root)).unknown == CPUs{4}, "minimum exceeds maximum");
    f.put("cpufreq/policy4/scaling_max_freq", "18446744073709551616");
    check(!sample(f.root).policies[1].maxKHz.value, "frequency overflow");
    f.put("cpufreq/policy4/scaling_max_freq", "5400000");
    f.put("cpufreq/policy4/scaling_driver", "other-driver");
    check(compareCaps(a, sample(f.root)).unknown == CPUs{4}, "driver replacement");
    f.put("cpufreq/boost", "2");
    check(!sample(f.root).globalBoost.value, "invalid flag");
    fs::remove(f.root / "online");
    check(sample(f.root).coverage == Coverage::partial, "no online mask");
    const auto absent = sample(f.root / "missing");
    check(absent.coverage == Coverage::unavailable && absent.enumerationError && absent.policies.empty(),
          "no CPUFreq backend");
}

void inputValidation() {
    Fixture f;
    for (const char* bad : {"3-2", "1,1", "1,,2", "2-", "0, ", "0-4294967295", "-1", "4294967296", "4 4"}) {
        f.put("cpufreq/policy4/affected_cpus", bad);
        const auto snap = sample(f.root);
        if (snap.coverage != Coverage::partial || snap.policies[1].onlineMembers.value)
            throw std::runtime_error("invalid CPU list accepted");
    }
    check(true, "nine invalid CPU list forms rejected");
    f.put("cpufreq/policy4/affected_cpus", "4");
    f.put("cpufreq/policy4/energy_performance_preference", std::string(8300, 'a'));
    const auto over = sample(f.root);
    check(!over.policies[1].epp.value && over.policies[1].epp.error == std::errc::value_too_large,
          "oversize input is not silently truncated");
    auto partial = over;
    partial.coverage = Coverage::changed;
    check(!compareCaps(partial, sample(f.root)).complete(), "race reported during collection");
    f.put("cpufreq/policy4/scaling_max_freq", "0");
    check(compareCaps(over, sample(f.root)).unknown == CPUs{4}, "zero ceiling cannot produce a drop");
}

void fullSizeExample() {
    Fixture f;
    f.put("online", "0-31");
    for (unsigned i = 0; i < 32; ++i) f.add(i, std::to_string(i));
    const auto before = sample(f.root);
    f.put("cpufreq/policy23/energy_performance_preference", "balance_performance");
    for (unsigned i = 16; i < 32; ++i)
        f.put("cpufreq/policy" + std::to_string(i) + "/scaling_max_freq", "4550000");
    const auto during = sample(f.root);
    check(during.coverage == Coverage::complete && during.policies.size() == 32 &&
          during.policies.at(0).epp.value == "performance" &&
          during.policies.at(23).epp.value == "balance_performance", "32 policies with one distinct EPP");
    const auto down = compareCaps(before, during);
    check(down.complete() && down.changes.size() == 16 && down.changes.front().policyId == 16 &&
          down.changes.back().policyId == 31, "cap reductions on exactly 16 of 32 policies");
    for (unsigned i = 16; i < 32; ++i)
        f.put("cpufreq/policy" + std::to_string(i) + "/scaling_max_freq", "5400000");
    const auto up = compareCaps(during, sample(f.root));
    check(up.complete() && up.changes.size() == 16 && up.changes.front().previous == 4550000 &&
          up.changes.front().current == 5400000, "cap recovery captured");
}
} // namespace

int main() try {
    topology();
    missingAttributes();
    inputValidation();
    fullSizeExample();
    std::cout << passed << " checks passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAIL  " << e.what() << '\n';
    return 1;
}
