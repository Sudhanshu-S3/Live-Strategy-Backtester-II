#ifndef HFT_SYSTEM_WEBSOCKETDATAHANDLER_H
#define HFT_SYSTEM_WEBSOCKETDATAHANDLER_H

#include <atomic>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>
#include <cstdint>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>

#include "../config/Config.h"
#include "../market/DepthCapture.h"
#include "../market/DepthParser.h"
#include "../market/DepthSync.h"
#include "../utils/BackgroundWorker.h"
#include "DataHandler.h"

namespace beast     = boost::beast;
namespace http      = beast::http;
namespace websocket = beast::websocket;
namespace net       = boost::asio;
namespace ssl       = boost::asio::ssl;
using tcp           = boost::asio::ip::tcp;

namespace hft_system
{

    // Live Binance spot order books.
    // Subscribes to <symbol>@depth[@100ms] for each configured symbol on one TLS WebSocket, keeps a
    // real local book per symbol (DepthSync: REST snapshot + sequence-checked diffs, resync on
    // gaps), and publishes an OrderBookEvent with the top `publish_levels` levels of that book
    // after every applied diff. Threads: one io thread runs the WebSocket and owns every DepthSync;
    // one worker thread does the blocking REST snapshot calls and posts the results back to the io
    // thread.
    class WebSocketDataHandler
        : public DataHandler
        , public std::enable_shared_from_this<WebSocketDataHandler>
    {
    public:
        // Blocking fetch of a REST depth snapshot body for (symbol, limit); throws on failure.
        using SnapshotFetcher = std::function<std::string(const std::string& symbol, int limit)>;

        // `fetcher` defaults to fetch_depth_snapshot(config.rest_host, ...).
        WebSocketDataHandler(std::shared_ptr<EventBus> event_bus,
                             const WebSocketConfig&    config,
                             SnapshotFetcher           fetcher = {});
        ~WebSocketDataHandler();

        void start() override;
        void stop() override;
        void run() override;

        // Process one raw text frame / one REST snapshot body exactly as if it had just arrived.
        // In normal operation these run on the io thread; tests call them directly without start().
        void handle_message(std::string_view message);
        void handle_snapshot(const std::string& symbol,
                             std::string_view   body,
                             SnapshotPurpose    purpose,
                             size_t             depth);

        // Fetch a fresh REST snapshot (with `limit` levels) for every synced symbol and compare its
        // top `depth` levels with the local book (DepthSync::begin_checkpoint). Thread-safe.
        void request_checkpoints(int    limit,
                                 size_t depth);

        struct Stats
        {
            uint64_t                              frames            = 0;
            uint64_t                              parse_errors      = 0;
            uint64_t                              order_book_events = 0;
            uint64_t                              reconnects        = 0;
            uint64_t                              rest_errors       = 0;
            std::map<std::string, DepthSyncStats> books;
        };

        // A consistent copy of the counters (taken on the io thread while it runs). Thread-safe.
        Stats stats();

    private:
        void  connect();
        void  on_resolve(beast::error_code           ec,
                         tcp::resolver::results_type results);
        void  on_connect(beast::error_code    ec,
                         const tcp::endpoint& endpoint);
        void  on_ssl_handshake(beast::error_code ec);
        void  on_handshake(beast::error_code ec);
        void  on_write(beast::error_code ec,
                       std::size_t       bytes_transferred);
        void  on_read(beast::error_code ec,
                      std::size_t       bytes_transferred);
        void  fail(beast::error_code ec,
                   const char*       what);
        void  schedule_reconnect();
        void  maybe_request_snapshot(DepthSync& sync);
        void  publish_book(const DepthSync& sync);
        Stats collect_stats() const;

        WebSocketConfig          config_;
        std::vector<std::string> symbols_;  // upper case, as in the stream's "s" field
        SnapshotFetcher          fetcher_;

        // --- io thread state (only touched on the io thread, or before start()) ---
        net::io_context   ioc_;
        ssl::context      ctx_{ssl::context::tlsv12_client};
        tcp::resolver     resolver_{ioc_};
        net::steady_timer reconnect_timer_{ioc_};
        std::optional<websocket::stream<beast::ssl_stream<tcp::socket>>>
            ws_;  // recreated per connection
        std::optional<net::executor_work_guard<net::io_context::executor_type>> work_guard_;
        beast::flat_buffer                                                      buffer_;
        std::string subscribe_msg_;  // must outlive the async_write that sends it
        DepthParser parser_;
        DepthUpdate update_;         // reused for every message
        std::map<std::string, DepthSync> syncs_;
        std::set<std::string>            sync_fetch_in_flight_;
        std::ofstream                    capture_;
        int                              reconnect_delay_s_ = 1;
        Stats                            counters_;

        std::atomic<bool>  stopping_{false};
        std::thread        ioc_thread_;
        std::promise<void> io_done_;
        BackgroundWorker   rest_worker_;  // declared last: stopped first in the destructor path
    };

}  // namespace hft_system

#endif  // HFT_SYSTEM_WEBSOCKETDATAHANDLER_H
