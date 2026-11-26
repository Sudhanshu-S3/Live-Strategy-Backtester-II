#include "../../include/data/WebSocketDataHandler.h"
#include "../../include/core/Log.h"
#include "../../include/market/DepthParser.h"
#include <algorithm>
#include "../../include/core/Utils.h"
#include <string>

namespace hft_system
{

    WebSocketDataHandler::WebSocketDataHandler(std::shared_ptr<EventBus> event_bus, const WebSocketConfig &config)
        : DataHandler(event_bus, "WebSocketDataHandler"),
          config_(config),
          resolver_(net::make_strand(ioc_)),
          ws_(net::make_strand(ioc_), ctx_) {}

    WebSocketDataHandler::~WebSocketDataHandler()
    {
        stop();
    }

    void WebSocketDataHandler::start()
    {
        Log::get_logger()->info("Connecting to {}:{}", config_.host, config_.port);
        resolver_.async_resolve(config_.host, std::to_string(config_.port),
                                beast::bind_front_handler(&WebSocketDataHandler::on_resolve, shared_from_this()));
        ioc_thread_ = std::thread([this]()
                                  { ioc_.run(); });
    }

    void WebSocketDataHandler::stop()
    {
        if (!ioc_.stopped())
        {
            net::dispatch(ioc_, [this]()
                          {
            beast::error_code ec;
            ws_.close(websocket::close_code::normal, ec);
            if (ec) fail(ec, "close"); });
        }
        if (ioc_thread_.joinable())
        {
            ioc_thread_.join();
        }
    }

    void WebSocketDataHandler::run() {} // Async operations are managed by io_context

    void WebSocketDataHandler::on_resolve(beast::error_code ec, tcp::resolver::results_type results)
    {
        if (ec)
            return fail(ec, "resolve");
        net::async_connect(
            beast::get_lowest_layer(ws_),
            results.begin(), results.end(),
            beast::bind_front_handler(&WebSocketDataHandler::on_connect, shared_from_this()));
    }

    void WebSocketDataHandler::on_connect(beast::error_code ec, tcp::resolver::results_type::iterator)
    {
        if (ec)
            return fail(ec, "connect");
        if (!SSL_set_tlsext_host_name(ws_.next_layer().native_handle(), config_.host.c_str()))
        {
            ec = beast::error_code(static_cast<int>(ERR_get_error()), net::error::get_ssl_category());
            return fail(ec, "set_sni");
        }
        ws_.next_layer().async_handshake(ssl::stream_base::client,
                                         beast::bind_front_handler(&WebSocketDataHandler::on_ssl_handshake, shared_from_this()));
    }

    void WebSocketDataHandler::on_ssl_handshake(beast::error_code ec)
    {
        if (ec)
            return fail(ec, "ssl_handshake");
        ws_.async_handshake(config_.host, config_.target,
                            beast::bind_front_handler(&WebSocketDataHandler::on_handshake, shared_from_this()));
    }

    void WebSocketDataHandler::on_handshake(beast::error_code ec)
    {
        if (ec)
            return fail(ec, "handshake");
        Log::get_logger()->info("WebSocket Handshake successful.");

        // **THE FIX IS HERE:** Manually build the JSON subscription string.
        std::string symbol_lower = config_.symbol;
        std::transform(symbol_lower.begin(), symbol_lower.end(), symbol_lower.begin(),
                       [](unsigned char c)
                       { return std::tolower(c); });

        std::string subscribe_msg =
            R"({"method":"SUBSCRIBE","params":[")" +
            symbol_lower +
            R"(@depth"],"id":1})";

        Log::get_logger()->info("Sending subscription message: {}", subscribe_msg);

        ws_.async_write(net::buffer(subscribe_msg),
                        beast::bind_front_handler(&WebSocketDataHandler::on_write, shared_from_this()));
    }

    void WebSocketDataHandler::on_write(beast::error_code ec, std::size_t)
    {
        if (ec)
            return fail(ec, "write");
        ws_.async_read(buffer_, beast::bind_front_handler(&WebSocketDataHandler::on_read, shared_from_this()));
    }

    void WebSocketDataHandler::on_read(beast::error_code ec, std::size_t)
    {
        if (ec)
            return fail(ec, "read");

        std::string message = beast::buffers_to_string(buffer_.data());
        process_message(message);

        buffer_.consume(buffer_.size());
        ws_.async_read(buffer_, beast::bind_front_handler(&WebSocketDataHandler::on_read, shared_from_this()));
    }

    void WebSocketDataHandler::on_close(beast::error_code ec)
    {
        if (ec)
            return fail(ec, "close");
        Log::get_logger()->info("WebSocket connection closed.");
    }

    void WebSocketDataHandler::fail(beast::error_code ec, const char *what)
    {
        Log::get_logger()->error("{}: {}", what, ec.message());
    }

    void WebSocketDataHandler::process_message(const std::string &message)
    {
        DepthUpdate update;
        std::string error;
        switch (parse_depth_update_naive(message, update, &error))
        {
        case ParseResult::Ack:
            Log::get_logger()->info("Subscription confirmed.");
            return;
        case ParseResult::Other:
            return; // Not an order book message, ignore it.
        case ParseResult::Error:
            Log::get_logger()->error("Error parsing WebSocket message: {}", error);
            return;
        case ParseResult::Update:
            break;
        }

        OrderBook book;
        book.symbol = update.symbol;
        book.timestamp = update.event_time_ms;
        for (const auto &level : update.bids)
            if (level.quantity > 1e-9)
                book.bids.push_back({level.price, level.quantity});
        for (const auto &level : update.asks)
            if (level.quantity > 1e-9)
                book.asks.push_back({level.price, level.quantity});

        if (!book.bids.empty() || !book.asks.empty())
        {
            auto ob_event = std::make_shared<OrderBookEvent>(book);
            event_bus_->publish(ob_event);
        }
    }

} // namespace hft_system