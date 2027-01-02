#include "mapp/proxy/resources.hpp"

#include <array>
#include <charconv>
#include <stdexcept>

namespace mapp::proxy {

bool ServiceLimits::valid() const {
    using namespace std::chrono_literals;
    const ServiceLimits ceiling;
    return projects && projects <= 64 &&
           connections && connections <= ceiling.connections &&
           streams && streams <= ceiling.streams &&
           queued && queued <= ceiling.queued &&
           header_bytes && header_bytes <= ceiling.header_bytes &&
           retained_bytes && retained_bytes <= ceiling.retained_bytes &&
           spool_bytes && spool_bytes <= ceiling.spool_bytes &&
           idle >= 1ms && idle <= ceiling.idle &&
           intercept >= 100ms && intercept <= ceiling.intercept &&
           drain >= 1ms && drain <= ceiling.drain;
}

std::optional<ServiceLimits> ServiceLimits::parse(std::string_view text) {
    std::array<unsigned, 10> values{};
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto end = text.find(',');
        if ((end == text.npos) != (i + 1 == values.size()))
            return {};
        const auto field = text.substr(0, end);
        if (field.empty() || field.front() == '0')
            return {};
        const auto last = field.data() + field.size();
        const auto parsed = std::from_chars(field.data(), last, values[i]);
        if (parsed.ec != std::errc{} || parsed.ptr != last)
            return {};
        if (end != text.npos)
            text.remove_prefix(end + 1);
    }
    using ms = std::chrono::milliseconds;
    ServiceLimits limits{values[0], values[1], values[2], values[3], values[4],
                         values[5], values[6], ms{values[7]}, ms{values[8]}, ms{values[9]}};
    if (!limits.valid())
        return {};
    return limits;
}

ServiceBudget::ServiceBudget(ServiceLimits value) : limits(value) {
    if (!limits.valid())
        throw std::invalid_argument("Invalid service resource limits");
}

std::shared_ptr<ServiceBudget::Partition>
ServiceBudget::reserve(const std::string& project, const std::shared_ptr<Source>& listener) {
    std::lock_guard lock(mutex_);
    std::erase_if(slots_, [](const auto& entry) { return entry.second.expired(); });
    const auto found = slots_.find(project);
    auto slot = found == slots_.end() ? nullptr : found->second.lock();
    if (!slot) {
        if (found == slots_.end() && slots_.size() >= limits.projects)
            return {};
        slot = std::make_shared<Partition>();
        slots_[project] = slot;
    }
    if (listener) {
        if (!slot->listener_.expired())
            return {};
        slot->listener_ = listener;
    }
    return slot;
}

bool ServiceBudget::sample(const std::string& project, ListenerStatus& status) {
    std::shared_ptr<Source> source;
    {
        std::lock_guard lock(mutex_);
        const auto found = slots_.find(project);
        if (found != slots_.end())
            if (auto slot = found->second.lock())
                source = slot->listener_.lock();
    }
    if (!source)
        return false;
    source->resource_status(status);
    return true;
}

} // namespace mapp::proxy
