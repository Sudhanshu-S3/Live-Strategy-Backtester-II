#include "../../include/data/WebSocketDataHandler.h"

#include <algorithm>
#include <boost/asio/connect.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <cctype>
#include <chrono>
#include <stdexcept>

#include "../../include/core/Log.h"
#include "../../include/events/Event.h"
#include "../../include/market/BinanceRest.h"

namespace hft_system
{

    namespace
    {
        int64_t now_ms()
        {
            using namespace std::chrono;
            return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        }

        std::string with_case(std::string s,
                              int (*convert)(int))
        {
            std::transform(s.begin(),
                           s.end(),
                           s.begin(),
                           [convert](unsigned char c) { return static_cast<char>(convert(c)); });
            return s;
        }
    }  // namespace

    WebSocketDataHandler::WebSocketDataHandler(std::shared_ptr<EventBus> event_bus,
                                               const WebSocketConfig&    config,
                                               SnapshotFetcher           fetcher)
        : DataHandler(event_bus,
                      "WebSocketDataHandler")
        , config_(config)
        , fetcher_(std::move(fetcher))
    {
        if (!fetcher_)
        {
            fetcher_ = [host = config_.rest_host](const std::string& symbol, int limit)
            { return fetch_depth_snapshot(host, symbol, limit); };
        }

        auto names =
            config_.symbols.empty() ? std::vector<std::string>{config_.symbol} : config_.symbols;
        for (const auto& name : names)
        {
            if (name.empty())
            {
                continue;
            }
            symbols_.push_back(with_case(name, ::toupper));
            syncs_.emplace(symbols_.back(), DepthSync(symbols_.back(), config_.history_limit));
        }

        if (!config_.capture_path.empty())
        {
            capture_.open(config_.capture_path, std::ios::out | std::ios::app);
            if (!capture_)
            {
                throw std::runtime_error("cannot open capture file " + config_.capture_path);
            }
        }

        // Fix: verify the server. The old context had no CA store and no verify mode (Asio's
        // default is verify_none), so any certificate, including a forged one, was accepted. Now
        // the chain must verify against the system CA store (and connect() checks the host name).
        ctx_.set_default_verify_paths();
        ctx_.set_verify_mode(ssl::verify_peer);
    }

    WebSocketDataHandler::~WebSocketDataHandler()
    {
        stop();
    }

    void WebSocketDataHandler::start()
    {
        if (ioc_thread_.joinable())
        {
            return;
        }
        work_guard_.emplace(net::make_work_guard(ioc_));  // keep run() alive between connections
        connect();
        ioc_thread_ = std::thread(
            [this]
            {
                try
                {
                    ioc_.run();
                }
                catch (const std::exception& e)
                {
                    Log::get_logger()->critical("WebSocket io thread: {}", e.what());
                }
                io_done_.set_value();
            });
    }

    void WebSocketDataHandler::stop()
    {
        rest_worker_.stop();  // lets a running REST call finish, drops queued ones
        if (!ioc_thread_.joinable())
        {
            capture_.flush();
            return;
        }
        stopping_ = true;
        net::post(ioc_,
                  [this]
                  {
                      beast::error_code ignored;
                      reconnect_timer_.cancel();
                      resolver_.cancel();
                      if (ws_ && ws_->is_open())
                      {
                          ws_->async_close(websocket::close_code::normal, [](beast::error_code) {});
                      }
                      else if (ws_)
                      {
                          beast::get_lowest_layer(*ws_).close(ignored);
                      }
                      work_guard_.reset();
                  });
        if (io_done_.get_future().wait_for(std::chrono::seconds(3)) != std::future_status::ready)
        {
            ioc_.stop();  // the server did not answer the close frame in time
        }
        ioc_thread_.join();
        capture_.flush();
    }

    void WebSocketDataHandler::run() {}  // Async operations are managed by io_context

    // ---------------------------------------------------------------------------------------------
    // Connection: resolve -> TCP connect -> TLS handshake -> WebSocket handshake -> SUBSCRIBE ->
    // read loop.

    void WebSocketDataHandler::connect()
    {
        ws_.emplace(ioc_, ctx_);
        // The chain is checked by verify_peer; this checks the certificate is for the host we asked
        // for.
        ws_->next_layer().set_verify_callback(ssl::host_name_verification(config_.host));
        buffer_.clear();
        Log::get_logger()->info("Connecting to {}:{}", config_.host, config_.port);
        resolver_.async_resolve(
            config_.host,
            std::to_string(config_.port),
            beast::bind_front_handler(&WebSocketDataHandler::on_resolve, shared_from_this()));
    }

    void WebSocketDataHandler::on_resolve(beast::error_code           ec,
                                          tcp::resolver::results_type results)
    {
        if (stopping_)
        {
            return;
        }
        if (ec)
        {
            return fail(ec, "resolve");
        }
        net::async_connect(
            beast::get_lowest_layer(*ws_),
            results,
            beast::bind_front_handler(&WebSocketDataHandler::on_connect, shared_from_this()));
    }

    void WebSocketDataHandler::on_connect(beast::error_code ec,
                                          const tcp::endpoint&)
    {
        if (stopping_)
        {
            return;
        }
        if (ec)
        {
            return fail(ec, "connect");
        }
        // SNI: the server needs the host name to pick its certificate.
        if (!SSL_set_tlsext_host_name(ws_->next_layer().native_handle(), config_.host.c_str()))
        {
            ec = beast::error_code(static_cast<int>(ERR_get_error()),
                                   net::error::get_ssl_category());
            return fail(ec, "set_sni");
        }
        ws_->next_layer().async_handshake(
            ssl::stream_base::client,
            beast::bind_front_handler(&WebSocketDataHandler::on_ssl_handshake, shared_from_this()));
    }

    void WebSocketDataHandler::on_ssl_handshake(beast::error_code ec)
    {
        if (stopping_)
        {
            return;
        }
        if (ec)
        {
            return fail(ec, "ssl_handshake");  // includes "certificate verify failed"
        }
        Log::get_logger()->info("TLS handshake OK, certificate verified for {}", config_.host);
        ws_->async_handshake(
            config_.host,
            config_.target,
            beast::bind_front_handler(&WebSocketDataHandler::on_handshake, shared_from_this()));
    }

    void WebSocketDataHandler::on_handshake(beast::error_code ec)
    {
        if (stopping_)
        {
            return;
        }
        if (ec)
        {
            return fail(ec, "handshake");
        }
        Log::get_logger()->info("WebSocket Handshake successful.");
        reconnect_delay_s_ = 1;

        // One SUBSCRIBE for every symbol's diff-depth stream, e.g. "btcusdt@depth@100ms".
        const std::string suffix = config_.depth_update_ms == 100 ? "@depth@100ms" : "@depth";
        std::string       params;
        for (const auto& symbol : symbols_)
        {
            params +=
                (params.empty() ? "\"" : ",\"") + with_case(symbol, ::tolower) + suffix + "\"";
        }
        // Fix: the message is a member, not a local. async_write only keeps a pointer to the bytes,
        // and the old local string was destroyed as soon as this function returned.
        subscribe_msg_ = R"({"method":"SUBSCRIBE","params":[)" + params + R"(],"id":1})";
        Log::get_logger()->info("Sending subscription message: {}", subscribe_msg_);
        ws_->async_write(
            net::buffer(subscribe_msg_),
            beast::bind_front_handler(&WebSocketDataHandler::on_write, shared_from_this()));
    }

    void WebSocketDataHandler::on_write(beast::error_code ec,
                                        std::size_t)
    {
        if (stopping_)
        {
            return;
        }
        if (ec)
        {
            return fail(ec, "write");
        }
        ws_->async_read(
            buffer_, beast::bind_front_handler(&WebSocketDataHandler::on_read, shared_from_this()));
    }

    void WebSocketDataHandler::on_read(beast::error_code ec,
                                       std::size_t)
    {
        if (stopping_)
        {
            return;
        }
        if (ec)
        {
            return fail(ec, "read");
        }

        // flat_buffer keeps the frame in one contiguous block, so it can be parsed in place.
        const auto data = buffer_.cdata();
        handle_message(std::string_view(static_cast<const char*>(data.data()), data.size()));
        buffer_.consume(buffer_.size());
        ws_->async_read(
            buffer_, beast::bind_front_handler(&WebSocketDataHandler::on_read, shared_from_this()));
    }

    void WebSocketDataHandler::fail(beast::error_code ec,
                                    const char*       what)
    {
        Log::get_logger()->error("{}: {}", what, ec.message());
        schedule_reconnect();
    }

    // Any connection failure: every book is now stale, so reset them all and reconnect with
    // backoff.
    void WebSocketDataHandler::schedule_reconnect()
    {
        ++counters_.reconnects;
        for (auto& [symbol, sync] : syncs_)
        {
            sync.reset();
        }
        Log::get_logger()->warn("Reconnecting in {} s", reconnect_delay_s_);
        reconnect_timer_.expires_after(std::chrono::seconds(reconnect_delay_s_));
        reconnect_delay_s_ = std::min(reconnect_delay_s_ * 2, 30);
        reconnect_timer_.async_wait(
            [this, self = shared_from_this()](beast::error_code ec)
            {
                if (!ec && !stopping_)
                {
                    connect();
                }
            });
    }

    // ---------------------------------------------------------------------------------------------
    // Messages and snapshots (io thread).

    void WebSocketDataHandler::handle_message(std::string_view message)
    {
        ++counters_.frames;
        if (capture_.is_open())
        {
            capture_.write(message.data(), static_cast<std::streamsize>(message.size()));
            capture_.put('\n');
        }

        std::string error;
        switch (parser_.parse(message, update_, &error))
        {
            case ParseResult::Ack:
                Log::get_logger()->info("Subscription confirmed.");
                return;
            case ParseResult::Other:
                return;  // not a depth update
            case ParseResult::Error:
                ++counters_.parse_errors;
                Log::get_logger()->error("Error parsing WebSocket message: {}", error);
                return;
            case ParseResult::Update:
                break;
        }

        auto it = syncs_.find(update_.symbol);
        if (it == syncs_.end())
        {
            return;  // a symbol we did not subscribe to
        }
        DepthSync& sync    = it->second;
        const bool changed = sync.on_update(update_);
        maybe_request_snapshot(sync);
        if (changed)
        {
            publish_book(sync);
        }
    }

    void WebSocketDataHandler::handle_snapshot(const std::string& symbol,
                                               std::string_view   body,
                                               SnapshotPurpose    purpose,
                                               size_t             depth)
    {
        if (capture_.is_open())
        {
            capture_ << make_snapshot_line(symbol, purpose, depth, now_ms(), std::string(body))
                     << '\n';
        }

        auto it = syncs_.find(symbol);
        if (it == syncs_.end())
        {
            return;
        }
        DepthSync& sync = it->second;

        DepthSnapshot snapshot;
        std::string   error;
        if (!parser_.parse_snapshot(body, symbol, snapshot, &error))
        {
            ++counters_.rest_errors;
            Log::get_logger()->error("{}: bad depth snapshot: {}", symbol, error);
            if (purpose == SnapshotPurpose::Sync)
            {
                sync.request_snapshot();
            }
            return;
        }

        if (purpose == SnapshotPurpose::Checkpoint)
        {
            sync.begin_checkpoint(snapshot, depth);
            return;
        }
        const bool was_synced = sync.state() == DepthSync::State::Synced;
        sync.on_snapshot(snapshot);
        if (!was_synced && sync.state() == DepthSync::State::Synced)
        {
            Log::get_logger()->info("{}: order book synced at update id {} ({} bids, {} asks)",
                                    symbol,
                                    sync.book().last_update_id(),
                                    sync.book().bid_levels(),
                                    sync.book().ask_levels());
            publish_book(sync);
        }
        maybe_request_snapshot(sync);  // e.g. the snapshot was too old
    }

    void WebSocketDataHandler::maybe_request_snapshot(DepthSync& sync)
    {
        const std::string symbol = sync.symbol();
        if (sync_fetch_in_flight_.count(symbol) || !sync.take_snapshot_request())
        {
            return;
        }
        sync_fetch_in_flight_.insert(symbol);
        const int limit = config_.snapshot_limit;
        rest_worker_.post(
            [this, symbol, limit]
            {
                // A few spaced retries, so a REST outage does not turn into a request storm.
                std::string body, error;
                for (int attempt = 0; attempt < 3; ++attempt)
                {
                    try
                    {
                        body = fetcher_(symbol, limit);
                        error.clear();
                        break;
                    }
                    catch (const std::exception& e)
                    {
                        error = e.what();
                    }
                    if (rest_worker_.sleep_unless_stopped(std::chrono::seconds(1 << attempt)))
                    {
                        break;
                    }
                }
                net::post(
                    ioc_,
                    [this, symbol, body = std::move(body), error = std::move(error)]
                    {
                        sync_fetch_in_flight_.erase(symbol);
                        if (!error.empty())
                        {
                            ++counters_.rest_errors;
                            Log::get_logger()->error("{}", error);
                            syncs_.at(symbol).request_snapshot();  // retried on the next update
                            return;
                        }
                        handle_snapshot(symbol, body, SnapshotPurpose::Sync, 0);
                    });
            });
    }

    void WebSocketDataHandler::request_checkpoints(int    limit,
                                                   size_t depth)
    {
        net::post(ioc_,
                  [this, limit, depth]
                  {
                      for (const auto& symbol : symbols_)
                      {
                          rest_worker_.post(
                              [this, symbol, limit, depth]
                              {
                                  std::string body, error;
                                  try
                                  {
                                      body = fetcher_(symbol, limit);
                                  }
                                  catch (const std::exception& e)
                                  {
                                      error = e.what();
                                  }
                                  net::post(
                                      ioc_,
                                      [this,
                                       symbol,
                                       depth,
                                       body  = std::move(body),
                                       error = std::move(error)]
                                      {
                                          if (!error.empty())
                                          {
                                              ++counters_.rest_errors;
                                              Log::get_logger()->error("checkpoint: {}", error);
                                              return;
                                          }
                                          handle_snapshot(
                                              symbol, body, SnapshotPurpose::Checkpoint, depth);
                                      });
                              });
                      }
                  });
    }

    // Fix: publish the real book. The old handler published each diff message as if it were a full
    // book (and dropped its qty-0 deletions), so consumers saw only the levels that had changed.
    void WebSocketDataHandler::publish_book(const DepthSync& sync)
    {
        OrderBook book;
        book.symbol    = sync.symbol();
        book.timestamp = update_.event_time_ms;
        std::vector<PriceLevel> bids, asks;
        sync.book().top_levels(static_cast<size_t>(config_.publish_levels), bids, asks);
        for (const auto& level : bids)
        {
            book.bids.push_back({level.price, level.quantity});
        }
        for (const auto& level : asks)
        {
            book.asks.push_back({level.price, level.quantity});
        }
        event_bus_->publish(std::make_shared<OrderBookEvent>(std::move(book)));
        ++counters_.order_book_events;
    }

    WebSocketDataHandler::Stats WebSocketDataHandler::collect_stats() const
    {
        Stats s = counters_;
        for (const auto& [symbol, sync] : syncs_)
        {
            s.books[symbol] = sync.stats();
        }
        return s;
    }

    WebSocketDataHandler::Stats WebSocketDataHandler::stats()
    {
        if (!ioc_thread_.joinable() || stopping_)
        {
            return collect_stats();  // no io thread running: nothing else touches the state
        }
        auto promise = std::make_shared<std::promise<Stats>>();
        auto result  = promise->get_future();
        net::post(ioc_, [this, promise] { promise->set_value(collect_stats()); });
        return result.get();
    }

}  // namespace hft_system
