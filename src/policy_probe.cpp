#include "policy_probe.hpp"
#include "sensorlimits.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <fcntl.h>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace ktc::energy {
namespace {
using Path = std::filesystem::path;
using Text = std::string_view;
using namespace ktc::policy_limits;

template<class T>
Reading<T> failed(std::error_code ec) { return {std::nullopt, ec}; }

template<class T>
Reading<T> invalid() { return failed<T>(std::make_error_code(std::errc::invalid_argument)); }

Reading<std::string> readLine(const Path& path, bool allowEmpty = false) {
    // One bounded sysfs read. Do not use file_size() to estimate the text length.
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd == -1) return failed<std::string>({errno, std::generic_category()});
    std::array<char, attributeBytes> buffer;
    ssize_t bytes;
    do {
        bytes = ::read(fd, buffer.data(), buffer.size());
    } while (bytes < 0 && errno == EINTR);
    const int savedErrno = errno;
    ::close(fd);
    if (bytes < 0) return failed<std::string>({savedErrno, std::generic_category()});
    if (static_cast<std::size_t>(bytes) == buffer.size())
        return failed<std::string>(std::make_error_code(std::errc::value_too_large));
    Text value(buffer.data(), static_cast<std::size_t>(bytes));
    // ASCII whitespace allowed around a single sysfs value.
    constexpr Text space = " \t\r\n";
    const auto start = value.find_first_not_of(space);
    if (start == Text::npos) {
        if (allowEmpty) return {std::string{}, {}};
        return invalid<std::string>();
    }
    value = value.substr(start, value.find_last_not_of(space) - start + 1);
    if (value.find_first_of("\r\n") != Text::npos || value.find('\0') != Text::npos)
        return invalid<std::string>();
    return {std::string(value), {}};
}

template<class T>
std::optional<T> number(Text text) {
    if (text.empty()) return std::nullopt;
    T n{};
    auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    if (ec != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return n;
}

Reading<KHz> freq(const Path& path) {
    const auto raw = readLine(path);
    if (!raw.value) return failed<KHz>(raw.error);
    const auto value = number<KHz>(*raw.value);
    if (!value || *value==0 || *value>ceilingKHz) return invalid<KHz>();
    return {value, {}};
}

Reading<bool> flag(const Path& path) {
    const auto raw = readLine(path);
    if (!raw.value) return failed<bool>(raw.error);
    if (*raw.value == "1") return {true, {}};
    if (*raw.value == "0") return {false, {}};
    return invalid<bool>();
}

Reading<CPUs> cpuList(const Path& path, bool allowEmpty = false) {
    const auto raw = readLine(path, allowEmpty);
    if (!raw.value) return failed<CPUs>(raw.error);
    Text remaining(*raw.value);
    CPUs out;
    // Accept both the online mask "0-3,8-9" and affected_cpus "0 1 2 3".
    while (!remaining.empty()) {
        const auto pos = remaining.find_first_of(", \t");
        const Text token = remaining.substr(0, pos);
        const auto dash = token.find('-');
        const auto first = number<unsigned>(token.substr(0, dash));
        const auto last = dash == Text::npos ? first : number<unsigned>(token.substr(dash + 1));
        if (!first || !last || *first > *last || *last >= maxCpuIds ||
            out.size() + (*last - *first + 1U) > maxCpuIds) return invalid<CPUs>();
        for (unsigned id = *first; id <= *last; ++id) out.push_back(id);
        if (pos == Text::npos) break;
        remaining.remove_prefix(pos);
        const auto sep = remaining.find_first_not_of(" \t");
        if (sep == Text::npos) return invalid<CPUs>();
        remaining.remove_prefix(sep);
        if (remaining.starts_with(',')) {
            remaining.remove_prefix(1);
            if (remaining.empty()) return invalid<CPUs>();
            const auto next = remaining.find_first_not_of(" \t");
            if (next == Text::npos) return invalid<CPUs>();
            remaining.remove_prefix(next);
        }
        if (remaining.empty()) return invalid<CPUs>();
    }
    std::sort(out.begin(), out.end());
    if (std::adjacent_find(out.begin(), out.end()) != out.end()) return invalid<CPUs>();
    return {std::move(out), {}};
}

Reading<CPUs> policyIds(const Path& root) {
    std::error_code ec;
    CPUs ids;
    std::filesystem::directory_iterator it(root, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (!name.starts_with("policy")) continue;
        const auto id = number<unsigned>(Text(name).substr(Text("policy").size()));
        if (id && *id<maxCpuIds && name == "policy" + std::to_string(*id)) {
            if (ids.size()>=maxLogicalCpus)
                return failed<CPUs>(std::make_error_code(std::errc::value_too_large));
            ids.push_back(*id);
        }
    }
    if (ec) return failed<CPUs>(ec);
    std::sort(ids.begin(), ids.end());
    return {std::move(ids), {}};
}

bool validLimit(const Policy& p) {
    return p.maxKHz.value && *p.maxKHz.value > 0 &&
        (!p.minKHz.value || *p.minKHz.value <= *p.maxKHz.value);
}
} // namespace

Snapshot sample(const Path& cpuRoot, const Snapshot* cached) {
    Snapshot out;
    out.begin = Clock::now();
    const auto base = cpuRoot / "cpufreq";
    out.online = cpuList(cpuRoot / "online");
    out.amdMode = readLine(cpuRoot / "amd_pstate/status");
    out.globalBoost = flag(base / "boost");
    const auto ids = policyIds(base);
    out.enumerationError = ids.error;
    const bool reuse=cached && cached->coverage==Coverage::complete &&
        cached->end<=out.begin && out.begin-cached->fullBegin<refreshPeriod &&
        cached->online.value==out.online.value && cached->amdMode.value==out.amdMode.value &&
        ids.value && cached->policies.size()==ids.value->size();
    out.fullBegin=reuse ? cached->fullBegin : out.begin;
    if (ids.value && !ids.value->empty()) {
        bool haveMembers = true;
        CPUs members;
        out.policies.reserve(ids.value->size());
        for (const auto id : *ids.value) {
            const Path dir = base / ("policy" + std::to_string(id));
            Policy p;
            p.id=id;
            p.onlineMembers=cpuList(dir / "affected_cpus",true);
            p.driver=readLine(dir / "scaling_driver");
            p.governor=readLine(dir / "scaling_governor");
            p.epp=readLine(dir / "energy_performance_preference");
            p.boost=flag(dir / "boost");
            p.minKHz=freq(dir / "scaling_min_freq");
            p.capBegin=Clock::now();
            p.maxKHz=freq(dir / "scaling_max_freq");
            if (p.minKHz.value && p.maxKHz.value && *p.minKHz.value>*p.maxKHz.value)
                p.maxKHz=invalid<KHz>();
            const auto* prior=reuse ? &cached->policies[out.policies.size()] : nullptr;
            if (prior && prior->id==id && p.driver.value && prior->driver.value==p.driver.value &&
                prior->onlineMembers.value==p.onlineMembers.value) {
                p.cpuInfoMaxKHz=prior->cpuInfoMaxKHz;
                p.availableGovernors=prior->availableGovernors;
            } else {
                p.cpuInfoMaxKHz=freq(dir / "cpuinfo_max_freq");
                p.availableGovernors=readLine(dir / "scaling_available_governors");
            }
            if (p.onlineMembers.value) {
                const auto& cpus = *p.onlineMembers.value;
                if (cpus.size()>maxCpuIds-members.size()) {
                    haveMembers=false;
                    p.onlineMembers=invalid<CPUs>();
                } else members.insert(members.end(), cpus.begin(), cpus.end());
            } else {
                haveMembers = false;
            }
            out.policies.push_back(std::move(p));
        }
        std::sort(members.begin(), members.end());
        const auto afterIds = policyIds(base);
        const auto afterOnline = cpuList(cpuRoot / "online");
        out.enumerationError = afterIds.error;
        out.coverage = Coverage::partial;
        if (afterIds.value && out.online.value && afterOnline.value) {
            if (*afterIds.value != *ids.value || *out.online.value != *afterOnline.value)
                out.coverage = Coverage::changed;
            else if (haveMembers && members == *out.online.value)
                out.coverage = Coverage::complete;
        }
    }
    out.end = Clock::now();
    return out;
}

Comparison compareCaps(const Snapshot& before, const Snapshot& after) {
    if (before.coverage != Coverage::complete || after.coverage != Coverage::complete ||
        before.online.value != after.online.value || before.policies.empty() ||
        before.policies.size() != after.policies.size() || after.begin < before.end)
        return {};
    Comparison diff{true, {}, {}};
    for (std::size_t i = 0; i < before.policies.size(); ++i) {
        const auto& a = before.policies[i];
        const auto& b = after.policies[i];
        if (a.id != b.id || !a.onlineMembers.value || a.onlineMembers.value != b.onlineMembers.value)
            return {};
        if (a.onlineMembers.value->empty()) continue;
        if (!a.driver.value || a.driver.value != b.driver.value || !validLimit(a) || !validLimit(b)) {
            diff.unknown.push_back(a.id);
        } else if (*a.maxKHz.value != *b.maxKHz.value) {
            diff.changes.push_back({a.id, *a.maxKHz.value, *b.maxKHz.value});
        }
    }
    return diff;
}
} // namespace ktc::energy
