#pragma once

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/stream.hpp>

#include <nghttp2/nghttp2.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace mapp::proxy::detail {

// One verified TLS hop. All methods and callbacks run on the listener worker.
// No HTTP/1 bytes are ever written to this stream. The caller owns TLS and
// retains the socket until outstanding asynchronous operations complete.
class H2Wire final : public std::enable_shared_from_this<H2Wire> {
  public:
    using TlsStream = boost::asio::ssl::stream<boost::asio::ip::tcp::socket&>;
    using Headers = std::vector<std::pair<std::string, std::string>>;
    enum class EventKind { headers, data, end, reset, closed, goaway, drained, written, failure };
    struct Event {
        EventKind kind = EventKind::failure;
        std::int32_t stream_id = 0;
        std::uint32_t error_code = 0;
        std::int32_t last_stream_id = 0;
        std::size_t bytes = 0;
        std::uint8_t frame_type = 0;
        std::uint8_t frame_flags = 0;
        int header_category = 0;
        bool end_stream = false;
        Headers headers;
        std::string data;
    };
    using Handler = std::function<void(Event&&)>;

    static std::shared_ptr<H2Wire> create(std::shared_ptr<TlsStream> tls, bool server,
                                           std::shared_ptr<void> socket_anchor,
                                           Handler handler);
    ~H2Wire();
    H2Wire(const H2Wire&) = delete;
    H2Wire& operator=(const H2Wire&) = delete;

    void set_header_limit(std::size_t bytes, std::function<void()> refused);
    void start();
    void shutdown();
    // request() reserves the sole next local stream ID without submitting
    // HEADERS to nghttp2. No other request can change it before flush(). The
    // caller commits capture admission, then explicitly calls flush().
    [[nodiscard]] std::int32_t request(const Headers& headers);
    [[nodiscard]] std::int32_t request_empty(const Headers& headers);
    void flush();
    [[nodiscard]] bool response(std::int32_t stream_id, const Headers& headers);
    [[nodiscard]] bool queue_data(std::int32_t stream_id, std::string data);
    [[nodiscard]] bool finish_body(std::int32_t stream_id, Headers trailers = {});
    [[nodiscard]] bool consume_stream(std::int32_t stream_id, std::size_t bytes);
    [[nodiscard]] bool reset(std::int32_t stream_id, std::uint32_t error_code);
    [[nodiscard]] bool goaway(std::int32_t last_stream_id, std::uint32_t error_code);
    [[nodiscard]] std::uint32_t next_stream_id() const;

  private:
    struct Outbound {
        std::deque<std::string> chunks;
        std::size_t offset = 0;
        std::size_t queued = 0;
        bool ended = false;
        Headers trailers;
    };
    struct HeaderBlock {
        Headers fields;
        std::size_t bytes = 0;
        int category = 0;
    };

    H2Wire(std::shared_ptr<TlsStream> tls, bool server, std::shared_ptr<void> socket_anchor,
           Handler handler);
    static int on_begin_headers(nghttp2_session*, const nghttp2_frame*, void*);
    static int on_header(nghttp2_session*, const nghttp2_frame*, const std::uint8_t*,
                         std::size_t, const std::uint8_t*, std::size_t, std::uint8_t,
                         void*);
    static int on_frame(nghttp2_session*, const nghttp2_frame*, void*);
    static int on_data(nghttp2_session*, std::uint8_t, std::int32_t,
                       const std::uint8_t*, std::size_t, void*);
    static int on_stream_close(nghttp2_session*, std::int32_t, std::uint32_t, void*);
    static nghttp2_ssize read_body(nghttp2_session*, std::int32_t, std::uint8_t*,
                                   std::size_t, std::uint32_t*, nghttp2_data_source*, void*);
    static std::vector<nghttp2_nv> name_values(const Headers& headers);
    bool bounded_headers(const Headers& headers) const;
    std::size_t header_limit_ = 65536;
    std::function<void()> header_refused_;
    void read_next();
    void pump();
    void dispatch();
    void fail();

    std::shared_ptr<TlsStream> tls_;
    std::shared_ptr<void> socket_anchor_;
    Handler handler_;
    nghttp2_session* session_ = nullptr;
    std::array<std::uint8_t, 16384> read_bytes_{};
    std::deque<std::string> write_frames_;
    std::size_t write_bytes_ = 0;
    bool writing_ = false;
    bool started_ = false;
    bool stopped_ = false;
    bool pumping_ = false;
    bool pump_again_ = false;
    std::map<std::int32_t, Outbound> outbound_;
    Headers pending_request_;
    std::int32_t pending_request_id_ = 0;
    bool pending_request_empty_ = false;
    std::map<std::int32_t, HeaderBlock> headers_;
    std::vector<Event> events_;
};

} // namespace mapp::proxy::detail
