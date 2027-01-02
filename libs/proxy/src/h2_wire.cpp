#include "h2_wire.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/write.hpp>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace mapp::proxy::detail {
namespace {
constexpr std::size_t max_header_bytes = 64 * 1024;
constexpr std::size_t max_stream_queue_bytes = 64 * 1024;
constexpr std::size_t max_wire_queue_bytes = 128 * 1024;
constexpr std::size_t max_peer_streams = 32;
} // namespace

H2Wire::H2Wire(std::shared_ptr<TlsStream> tls, bool server,
               std::shared_ptr<void> socket_anchor,
               Handler handler)
    : tls_(tls), socket_anchor_(std::move(socket_anchor)), handler_(std::move(handler)) {
    nghttp2_session_callbacks* callbacks = nullptr;
    nghttp2_option* option = nullptr;
    if (nghttp2_session_callbacks_new(&callbacks) != 0 ||
        nghttp2_option_new(&option) != 0) {
        nghttp2_session_callbacks_del(callbacks);
        nghttp2_option_del(option);
        throw std::bad_alloc();
    }
    nghttp2_session_callbacks_set_on_begin_headers_callback(callbacks, on_begin_headers);
    nghttp2_session_callbacks_set_on_header_callback(callbacks, on_header);
    nghttp2_session_callbacks_set_on_frame_recv_callback(callbacks, on_frame);
    nghttp2_session_callbacks_set_on_data_chunk_recv_callback(callbacks, on_data);
    nghttp2_session_callbacks_set_on_stream_close_callback(callbacks, on_stream_close);
    nghttp2_option_set_no_auto_window_update(option, 1);
    const int result = server ? nghttp2_session_server_new2(&session_, callbacks, this, option)
                              : nghttp2_session_client_new2(&session_, callbacks, this, option);
    nghttp2_session_callbacks_del(callbacks);
    nghttp2_option_del(option);
    if (result != 0)
        throw std::bad_alloc();
    const nghttp2_settings_entry settings[] = {
        {NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, max_peer_streams},
        {NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE, 65535},
        {NGHTTP2_SETTINGS_ENABLE_PUSH, 0},
    };
    if (nghttp2_submit_settings(session_, NGHTTP2_FLAG_NONE, settings,
                                server ? 2 : 3) != 0) {
        nghttp2_session_del(session_);
        session_ = nullptr;
        throw std::runtime_error("Could not initialize HTTP/2 settings");
    }
}

H2Wire::~H2Wire() { nghttp2_session_del(session_); }

std::shared_ptr<H2Wire> H2Wire::create(std::shared_ptr<TlsStream> tls, bool server,
                                       std::shared_ptr<void> socket_anchor,
                                       Handler handler) {
    return std::shared_ptr<H2Wire>(
        new H2Wire(tls, server, std::move(socket_anchor), std::move(handler)));
}

void H2Wire::set_header_limit(std::size_t bytes, std::function<void()> refused) {
    header_limit_ = (std::min)(bytes, max_header_bytes);
    header_refused_ = std::move(refused);
}

void H2Wire::start() {
    auto lifetime = shared_from_this();
    if (started_ || stopped_)
        return;
    started_ = true;
    pump();
    read_next();
}

void H2Wire::shutdown() {
    stopped_ = true;
    handler_ = {};
    events_.clear();
    outbound_.clear();
    pending_request_.clear();
    pending_request_id_ = 0;
    headers_.clear();
}

std::vector<nghttp2_nv> H2Wire::name_values(const Headers& headers) {
    std::vector<nghttp2_nv> values;
    values.reserve(headers.size());
    for (const auto& [name, value] : headers) {
        // Event normalizes headers without exposing HPACK flags. Never index
        // any forwarded field, including an unfamiliar pseudo field.
        const bool sensitive = true;
        values.push_back({reinterpret_cast<std::uint8_t*>(const_cast<char*>(name.data())),
                          reinterpret_cast<std::uint8_t*>(const_cast<char*>(value.data())),
                          name.size(), value.size(),
                          static_cast<std::uint8_t>(sensitive ? NGHTTP2_NV_FLAG_NO_INDEX
                                                              : NGHTTP2_NV_FLAG_NONE)});
    }
    return values;
}

bool H2Wire::bounded_headers(const Headers& headers) const {
    if (headers.empty() || headers.size() > 256)
        return false;
    std::size_t total = 0;
    for (const auto& [name, value] : headers) {
        if (name.empty() || name.size() > 1024 || value.size() > 8192 ||
            name.size() + value.size() > header_limit_ - total) {
            if (header_refused_) header_refused_();
            return false;
        }
        total += name.size() + value.size();
    }
    return true;
}

std::int32_t H2Wire::request(const Headers& headers) {
    if (stopped_ || pending_request_id_ || outbound_.size() >= max_peer_streams ||
        !bounded_headers(headers))
        return -1;
    const auto id = nghttp2_session_get_next_stream_id(session_);
    if (id == 0 || id > static_cast<std::uint32_t>(INT32_MAX))
        return -1;
    pending_request_ = headers;
    pending_request_id_ = static_cast<std::int32_t>(id);
    pending_request_empty_ = false;
    return pending_request_id_;
}

std::int32_t H2Wire::request_empty(const Headers& headers) {
    const auto id = request(headers);
    if (id > 0) pending_request_empty_ = true;
    return id;
}

void H2Wire::flush() {
    if (stopped_)
        return;
    if (pending_request_id_) {
        const auto values = name_values(pending_request_);
        nghttp2_data_provider2 provider{};
        provider.source.ptr = this;
        provider.read_callback = read_body;
        const auto assigned = nghttp2_submit_request2(session_, nullptr, values.data(),
                                                        values.size(),
                                                        pending_request_empty_ ? nullptr : &provider,
                                                        nullptr);
        if (assigned != pending_request_id_) {
            fail();
            return;
        }
        outbound_.try_emplace(assigned);
        if (pending_request_empty_) outbound_.at(assigned).ended = true;
        pending_request_.clear();
        pending_request_id_ = 0;
        pending_request_empty_ = false;
    }
    pump();
}

bool H2Wire::response(std::int32_t stream_id, const Headers& headers) {
    if (stopped_ || stream_id <= 0 || outbound_.contains(stream_id) ||
        outbound_.size() >= max_peer_streams ||
        !bounded_headers(headers))
        return false;
    const auto values = name_values(headers);
    nghttp2_data_provider2 provider{};
    provider.source.ptr = this;
    provider.read_callback = read_body;
    if (nghttp2_submit_response2(session_, stream_id, values.data(), values.size(),
                                 &provider) != 0)
        return false;
    outbound_.try_emplace(stream_id);
    pump();
    return true;
}

bool H2Wire::queue_data(std::int32_t stream_id, std::string data) {
    auto it = outbound_.find(stream_id);
    if (stopped_ || it == outbound_.end() || it->second.ended ||
        data.size() > max_stream_queue_bytes - it->second.queued)
        return false;
    if (!data.empty()) {
        it->second.queued += data.size();
        it->second.chunks.push_back(std::move(data));
    }
    nghttp2_session_resume_data(session_, stream_id);
    pump();
    return true;
}

bool H2Wire::finish_body(std::int32_t stream_id, Headers trailers) {
    auto it = outbound_.find(stream_id);
    if (stopped_ || it == outbound_.end() || it->second.ended ||
        (!trailers.empty() && !bounded_headers(trailers)))
        return false;
    it->second.ended = true;
    it->second.trailers = std::move(trailers);
    nghttp2_session_resume_data(session_, stream_id);
    pump();
    return true;
}

bool H2Wire::consume_stream(std::int32_t stream_id, std::size_t bytes) {
    if (stopped_ || stream_id <= 0 ||
        nghttp2_session_consume_stream(session_, stream_id, bytes) != 0)
        return false;
    pump();
    return true;
}

bool H2Wire::reset(std::int32_t stream_id, std::uint32_t error_code) {
    if (stopped_ || stream_id <= 0 ||
        nghttp2_submit_rst_stream(session_, NGHTTP2_FLAG_NONE, stream_id, error_code) != 0)
        return false;
    pump();
    return true;
}

bool H2Wire::goaway(std::int32_t last_stream_id, std::uint32_t error_code) {
    if (stopped_ || last_stream_id < 0 ||
        nghttp2_submit_goaway(session_, NGHTTP2_FLAG_NONE, last_stream_id, error_code,
                              nullptr, 0) != 0)
        return false;
    pump();
    return true;
}

std::uint32_t H2Wire::next_stream_id() const {
    return nghttp2_session_get_next_stream_id(session_);
}

int H2Wire::on_begin_headers(nghttp2_session*, const nghttp2_frame* frame, void* user) {
    auto& self = *static_cast<H2Wire*>(user);
    if (frame->hd.type != NGHTTP2_HEADERS)
        return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
    try {
        auto& block = self.headers_[frame->hd.stream_id];
        block = {};
        block.category = frame->headers.cat;
        return 0;
    } catch (...) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
}

int H2Wire::on_header(nghttp2_session*, const nghttp2_frame* frame,
                      const std::uint8_t* name, std::size_t name_length,
                      const std::uint8_t* value, std::size_t value_length,
                      std::uint8_t, void* user) {
    auto& self = *static_cast<H2Wire*>(user);
    auto it = self.headers_.find(frame->hd.stream_id);
    if (it == self.headers_.end() || it->second.fields.size() >= 256 ||
        name_length > self.header_limit_ ||
        value_length > self.header_limit_ - name_length ||
        it->second.bytes > self.header_limit_ - name_length - value_length) {
        if (self.header_refused_) self.header_refused_();
        return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
    }
    try {
        it->second.fields.emplace_back(std::string(reinterpret_cast<const char*>(name),
                                                    name_length),
                                       std::string(reinterpret_cast<const char*>(value),
                                                   value_length));
        it->second.bytes += name_length + value_length;
        return 0;
    } catch (...) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
}

int H2Wire::on_frame(nghttp2_session*, const nghttp2_frame* frame, void* user) {
    auto& self = *static_cast<H2Wire*>(user);
    try {
        if (frame->hd.type == NGHTTP2_HEADERS) {
            auto it = self.headers_.find(frame->hd.stream_id);
            if (it != self.headers_.end()) {
                Event event;
                event.kind = EventKind::headers;
                event.stream_id = frame->hd.stream_id;
                event.header_category = it->second.category;
                event.end_stream = (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) != 0;
                event.headers = std::move(it->second.fields);
                self.events_.push_back(std::move(event));
                self.headers_.erase(it);
            }
        } else if (frame->hd.type == NGHTTP2_DATA &&
                   (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) != 0) {
            Event event;
            event.kind = EventKind::end;
            event.stream_id = frame->hd.stream_id;
            self.events_.push_back(std::move(event));
        } else if (frame->hd.type == NGHTTP2_RST_STREAM) {
            Event event;
            event.kind = EventKind::reset;
            event.stream_id = frame->hd.stream_id;
            event.error_code = frame->rst_stream.error_code;
            self.events_.push_back(std::move(event));
        } else if (frame->hd.type == NGHTTP2_GOAWAY) {
            Event event;
            event.kind = EventKind::goaway;
            event.last_stream_id = frame->goaway.last_stream_id;
            event.error_code = frame->goaway.error_code;
            self.events_.push_back(std::move(event));
        }
        return 0;
    } catch (...) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
}

int H2Wire::on_data(nghttp2_session* session, std::uint8_t,
                    std::int32_t stream_id, const std::uint8_t* data,
                    std::size_t length, void* user) {
    auto& self = *static_cast<H2Wire*>(user);
    try {
        Event event;
        event.kind = EventKind::data;
        event.stream_id = stream_id;
        event.data.assign(reinterpret_cast<const char*>(data), length);
        self.events_.push_back(std::move(event));
        // Connection credit is independent of stream credit. A paused stream
        // therefore cannot exhaust the window shared by its siblings.
        return nghttp2_session_consume_connection(session, length) == 0
                   ? 0 : NGHTTP2_ERR_CALLBACK_FAILURE;
    } catch (...) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
}

int H2Wire::on_stream_close(nghttp2_session*, std::int32_t stream_id,
                            std::uint32_t error_code, void* user) {
    auto& self = *static_cast<H2Wire*>(user);
    try {
        self.outbound_.erase(stream_id);
        self.headers_.erase(stream_id);
        Event event;
        event.kind = EventKind::closed;
        event.stream_id = stream_id;
        event.error_code = error_code;
        self.events_.push_back(std::move(event));
        return 0;
    } catch (...) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
}

nghttp2_ssize H2Wire::read_body(nghttp2_session* session, std::int32_t stream_id,
                                std::uint8_t* buffer, std::size_t length,
                                std::uint32_t* flags, nghttp2_data_source*, void* user) {
    auto& self = *static_cast<H2Wire*>(user);
    auto it = self.outbound_.find(stream_id);
    if (it == self.outbound_.end())
        return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
    auto& body = it->second;
    if (body.chunks.empty() && !body.ended)
        return NGHTTP2_ERR_DEFERRED;
    length = (std::min)(length, std::size_t{16384});
    std::size_t copied = 0;
    while (copied < length && !body.chunks.empty()) {
        auto& chunk = body.chunks.front();
        const auto amount = (std::min)(length - copied, chunk.size() - body.offset);
        std::memcpy(buffer + copied, chunk.data() + body.offset, amount);
        copied += amount;
        body.offset += amount;
        body.queued -= amount;
        if (body.offset == chunk.size()) {
            body.chunks.pop_front();
            body.offset = 0;
        }
    }
    try {
        if (copied) {
            Event event;
            event.kind = EventKind::drained;
            event.stream_id = stream_id;
            event.bytes = copied;
            self.events_.push_back(std::move(event));
        }
        if (body.ended && body.chunks.empty()) {
            *flags |= NGHTTP2_DATA_FLAG_EOF;
            if (!body.trailers.empty()) {
                *flags |= NGHTTP2_DATA_FLAG_NO_END_STREAM;
                const auto values = name_values(body.trailers);
                if (nghttp2_submit_trailer(session, stream_id, values.data(),
                                           values.size()) != 0)
                    return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
                body.trailers.clear();
            }
        }
        return static_cast<nghttp2_ssize>(copied);
    } catch (...) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
}

void H2Wire::dispatch() {
    if (events_.empty())
        return;
    auto events = std::move(events_);
    events_.clear();
    for (auto& event : events) {
        if (stopped_ || !handler_)
            return;
        try {
            handler_(std::move(event));
        } catch (...) {
            fail();
            return;
        }
    }
}

void H2Wire::read_next() {
    if (stopped_)
        return;
    auto self = shared_from_this();
    tls_->async_read_some(boost::asio::buffer(read_bytes_),
        [self](const boost::system::error_code& error, std::size_t length) {
            if (self->stopped_)
                return;
            if (error || length == 0) {
                self->fail();
                return;
            }
            std::size_t offset = 0;
            while (offset < length) {
                const auto used = nghttp2_session_mem_recv2(self->session_,
                                                             self->read_bytes_.data() + offset,
                                                             length - offset);
                if (used <= 0) {
                    self->fail();
                    return;
                }
                offset += static_cast<std::size_t>(used);
            }
            self->dispatch();
            if (!self->stopped_)
                self->pump();
            if (!self->stopped_)
                self->read_next();
        });
}

void H2Wire::pump() {
    auto lifetime = shared_from_this();
    if (stopped_)
        return;
    if (pumping_) {
        pump_again_ = true;
        return;
    }
    pumping_ = true;
    do {
        pump_again_ = false;
        // Leave space for a complete bounded DATA/HEADERS frame, even while
        // a slow TLS writer holds several earlier frames in this queue.
        while (write_bytes_ <= max_wire_queue_bytes - max_header_bytes - 16384) {
            const std::uint8_t* data = nullptr;
            const auto length = nghttp2_session_mem_send2(session_, &data);
            if (length < 0) {
                pumping_ = false;
                fail();
                return;
            }
            if (length == 0)
                break;
            if (static_cast<std::size_t>(length) > max_wire_queue_bytes - write_bytes_) {
                pumping_ = false;
                fail();
                return;
            }
            try {
                write_frames_.emplace_back(reinterpret_cast<const char*>(data),
                                           static_cast<std::size_t>(length));
            } catch (...) {
                pumping_ = false;
                fail();
                return;
            }
            write_bytes_ += static_cast<std::size_t>(length);
        }
        dispatch();
    } while (pump_again_ && !stopped_);
    pumping_ = false;
    if (stopped_ || writing_ || write_frames_.empty())
        return;
    writing_ = true;
    auto self = shared_from_this();
    boost::asio::async_write(*tls_, boost::asio::buffer(write_frames_.front()),
        [self](const boost::system::error_code& error, std::size_t) {
            if (self->stopped_)
                return;
            if (error) {
                self->fail();
                return;
            }
            // Report only fully written TLS bytes. nghttp2's data-provider
            // callback reports serialization into this bounded queue, which
            // is too early for durable transmitted/delivered history.
            try {
                const auto& wire = self->write_frames_.front();
                std::size_t offset = wire.rfind("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 0) == 0
                                         ? 24 : 0;
                while (offset + 9 <= wire.size()) {
                const auto* h = reinterpret_cast<const unsigned char*>(wire.data() + offset);
                const auto body = (static_cast<std::size_t>(h[0]) << 16) |
                                  (static_cast<std::size_t>(h[1]) << 8) | h[2];
                if (offset + 9 + body > wire.size())
                    break;
                const auto id = static_cast<std::int32_t>(
                    ((static_cast<std::uint32_t>(h[5]) & 0x7f) << 24) |
                    (static_cast<std::uint32_t>(h[6]) << 16) |
                    (static_cast<std::uint32_t>(h[7]) << 8) | h[8]);
                if (id > 0) {
                    Event event;
                    event.kind = EventKind::written;
                    event.stream_id = id;
                    event.frame_type = h[3];
                    event.frame_flags = h[4];
                    event.bytes = h[3] == NGHTTP2_DATA ? body : 0;
                    self->events_.push_back(std::move(event));
                }
                    offset += 9 + body;
                }
            } catch (...) {
                self->fail();
                return;
            }
            self->write_bytes_ -= self->write_frames_.front().size();
            self->write_frames_.pop_front();
            self->writing_ = false;
            self->dispatch();
            self->pump();
        });
}

void H2Wire::fail() {
    auto lifetime = shared_from_this();
    if (stopped_)
        return;
    Event event;
    event.kind = EventKind::failure;
    if (handler_) {
        try { handler_(std::move(event)); } catch (...) {}
    }
    shutdown();
}

} // namespace mapp::proxy::detail
