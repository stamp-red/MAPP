#pragma once

#include <chrono>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace mapp::proxy {

// One non-borrowable partition per active project. The service total for an
// additive resource is projects times the partition size.
struct ServiceLimits {
    std::size_t projects = 2;
    std::size_t connections = 128;
    std::size_t streams = 1024;
    std::size_t queued = 64;
    std::size_t header_bytes = 65536;
    std::size_t retained_bytes = 1048576;
    std::size_t spool_bytes = 268435456;
    std::chrono::milliseconds idle{60000};
    std::chrono::milliseconds intercept{120000};
    std::chrono::milliseconds drain{10000};

    [[nodiscard]] bool valid() const;
    [[nodiscard]] static std::optional<ServiceLimits> parse(std::string_view text);
};

struct ListenerStatus;

class ServiceBudget {
  public:
    struct Source {
        virtual ~Source() = default;
        virtual void resource_status(ListenerStatus& status) const = 0;
    };
    class Partition {
        friend class ServiceBudget;
        std::weak_ptr<Source> listener_;
    };

    explicit ServiceBudget(ServiceLimits limits = {});
    const ServiceLimits limits;

    // The listener and its temporary files share one slot. A failed bind,
    // a stopped listener or the last cleaned spool releases its reference.
    [[nodiscard]] std::shared_ptr<Partition> reserve(const std::string& project,
                                                     const std::shared_ptr<Source>& listener = {});
    [[nodiscard]] bool sample(const std::string& project, ListenerStatus& status);

  private:
    std::mutex mutex_;
    std::map<std::string, std::weak_ptr<Partition>> slots_;
};

} // namespace mapp::proxy
