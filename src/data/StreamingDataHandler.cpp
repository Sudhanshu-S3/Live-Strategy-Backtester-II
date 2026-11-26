#include "../../include/data/StreamingDataHandler.h"

#include <exception>

#include "../../include/core/Log.h"

namespace hft_system
{

    StreamingDataHandler::StreamingDataHandler(std::shared_ptr<EventBus>  event_bus,
                                               std::string                symbol,
                                               std::shared_ptr<BarSource> source,
                                               std::string                record_path,
                                               BarObserver                on_bar,
                                               HistoryObserver            on_history_done)
        : DataHandler(event_bus,
                      "StreamingDataHandler")
        , symbol_(std::move(symbol))
        , source_(std::move(source))
        , record_path_(std::move(record_path))
        , on_bar_(std::move(on_bar))
        , on_history_done_(std::move(on_history_done))
    {
    }

    StreamingDataHandler::~StreamingDataHandler()
    {
        stop();
    }

    void StreamingDataHandler::start()
    {
        if (!record_path_.empty())
        {
            recording_.open(record_path_, std::ios::trunc);
            if (recording_)
            {
                recording_ << "timestamp,open,high,low,close,volume\n";
            }
            else
            {
                Log::get_logger()->error(
                    "{}: could not open recording {}; this run cannot be replayed.",
                    name_,
                    record_path_);
            }
        }
        is_running_.store(true);
        data_thread_ = std::thread(&StreamingDataHandler::run, this);
    }

    void StreamingDataHandler::stop()
    {
        is_running_.store(false);
        if (source_)
        {
            source_->request_stop();
        }
        if (data_thread_.joinable())
        {
            data_thread_.join();
        }
    }

    bool StreamingDataHandler::to_event_fields(const OhlcvBar& bar,
                                               double&         open,
                                               double&         high,
                                               double&         low,
                                               double&         close,
                                               double&         volume) const
    {
        // std::stod, as HistoricCSVDataHandler uses, so a replay of the recording converts
        // each field to the identical double.
        try
        {
            open   = std::stod(bar.open);
            high   = std::stod(bar.high);
            low    = std::stod(bar.low);
            close  = std::stod(bar.close);
            volume = std::stod(bar.volume);
            return true;
        }
        catch (const std::exception& e)
        {
            Log::get_logger()->error(
                "{}: skipping unreadable bar {}: {}", name_, bar.label, e.what());
            return false;
        }
    }

    void StreamingDataHandler::record(const OhlcvBar& bar)
    {
        if (!recording_.is_open())
        {
            return;
        }
        recording_ << bar.start_epoch_seconds << ',' << bar.open << ',' << bar.high << ','
                   << bar.low << ',' << bar.close << ',' << bar.volume << '\n';
        // Flushed per bar, so a run that dies part-way still leaves a replayable record.
        recording_.flush();
    }

    void StreamingDataHandler::run()
    {
        try
        {
            const auto history = source_->history();
            for (const OhlcvBar& bar : history)
            {
                if (!is_running_.load())
                {
                    break;
                }
                double open, high, low, close, volume;
                if (!to_event_fields(bar, open, high, low, close, volume))
                {
                    continue;
                }
                record(bar);
                event_bus_->publish(std::make_shared<WarmUpEvent>(
                    MarketEvent(symbol_, open, high, low, close, volume, bar.start_epoch_seconds)));
                event_bus_->wait_until_idle();
                ++warm_up_bars_;
            }
            if (!history.empty())
            {
                Log::get_logger()->info(
                    "{}: warmed up on {} bars of history ({} to {}); nothing was traded on them.",
                    name_,
                    warm_up_bars_.load(),
                    history.front().label,
                    history.back().label);
            }
            if (on_history_done_)
            {
                on_history_done_();
            }

            while (is_running_.load())
            {
                const auto bars = source_->next();
                if (bars.empty())
                {
                    break;
                }
                for (const OhlcvBar& bar : bars)
                {
                    double open, high, low, close, volume;
                    if (!to_event_fields(bar, open, high, low, close, volume))
                    {
                        continue;
                    }
                    record(bar);
                    Log::get_logger()->info("Bar {}  O {}  H {}  L {}  C {}  V {}",
                                            bar.label,
                                            bar.open,
                                            bar.high,
                                            bar.low,
                                            bar.close,
                                            bar.volume);
                    event_bus_->publish(std::make_shared<MarketEvent>(
                        symbol_, open, high, low, close, volume, bar.start_epoch_seconds));
                    // Lockstep, as for a file: the bar's signal, order and fill are all
                    // processed before anything else happens.
                    event_bus_->wait_until_idle();
                    ++live_bars_;
                    if (on_bar_)
                    {
                        on_bar_(bar);
                    }
                }
            }
        }
        catch (const std::exception& e)
        {
            Log::get_logger()->error("{}: bar source failed: {}", name_, e.what());
        }

        if (recording_.is_open())
        {
            recording_.flush();
        }

        // Signal completion, however the stream ended.
        event_bus_->publish(std::make_shared<Event>(EventType::SYSTEM));
    }

}  // namespace hft_system
