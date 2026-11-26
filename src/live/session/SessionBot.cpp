#include "../../../include/live/session/SessionBot.h"

#include <cctype>
#include <cstdio>

#include "../../../include/analytics/Performance.h"
#include "../../../include/live/risk/guards/Guards.h"

namespace hft_system::live
{
    namespace
    {
        // Paise as rupees in a double, for the run file only: it is display data for the web
        // UI. The bot's own books never leave Paise.
        double rupees(Paise amount)
        {
            return static_cast<double>(amount.raw()) / 100.0;
        }

        hft_system::OrderDirection direction(Side side)
        {
            return side == Side::BUY ? hft_system::OrderDirection::BUY
                                     : hft_system::OrderDirection::SELL;
        }

        // The engine reads a bar exactly as it reads a CSV row (std::stod), so a signal here
        // is the one a backtest over the recorded session gives. Throws on unreadable text.
        hft_system::MarketEvent to_market_event(const std::string&          symbol,
                                                const hft_system::OhlcvBar& bar)
        {
            return hft_system::MarketEvent(symbol,
                                           std::stod(bar.open),
                                           std::stod(bar.high),
                                           std::stod(bar.low),
                                           std::stod(bar.close),
                                           std::stod(bar.volume),
                                           bar.start_epoch_seconds);
        }
    }  // namespace

    SessionBot::SessionBot(LiveConfig                                 config,
                           Settings                                   settings,
                           std::shared_ptr<IBroker>                   broker,
                           std::shared_ptr<hft_system::SignalEngine>  engine,
                           std::shared_ptr<IClock>                    clock,
                           std::shared_ptr<hft_system::RunFileWriter> run_file,
                           std::shared_ptr<PriceBoard>                prices)
        : config_(std::move(config))
        , settings_(std::move(settings))
        , cost_model_(config_.costs)
        , guards_(make_guard_chain())
        , broker_(std::move(broker))
        , engine_(std::move(engine))
        , clock_(std::move(clock))
        , run_file_(std::move(run_file))
        , prices_(std::move(prices))
    {
        auto view = account();
        equity_curve_.push_back(
            rupees(view.is_ok() ? view.value().cash : config_.paper.starting_cash));
    }

    GuardChain SessionBot::make_guard_chain()
    {
        GuardChain chain;
        chain.add(std::make_unique<KillSwitchGuard>());
        chain.add(std::make_unique<SegmentGuard>());
        chain.add(std::make_unique<PositionGuard>());
        chain.add(std::make_unique<PriceSanityGuard>());
        chain.add(std::make_unique<CashGuard>());
        return chain;
    }

    Result<SessionBot::AccountView> SessionBot::account()
    {
        auto funds = broker_->get_funds();
        if (funds.is_err())
        {
            return Result<AccountView>(funds.error());
        }
        auto holdings = broker_->get_holdings();
        if (holdings.is_err())
        {
            return Result<AccountView>(holdings.error());
        }

        AccountView view;
        view.cash = funds.value().available_cash;
        for (const Holding& holding : holdings.value())
        {
            if (holding.trading_symbol == settings_.trading_symbol)
            {
                view.holding  = holding.total_quantity();
                // A session squares off intraday, so today's shares count. A broker that
                // disallows that refuses the order, and the refusal is recorded.
                view.sellable = holding.quantity + holding.t1_quantity;
            }
        }
        return Result<AccountView>::ok(view);
    }

    void SessionBot::warm_up(const hft_system::OhlcvBar& bar)
    {
        try
        {
            const auto event = to_market_event(settings_.trading_symbol, bar);
            engine_->warm_up(event);
            run_file_->add_bar(bar.start_epoch_seconds,
                               event.open,
                               event.high,
                               event.low,
                               event.close,
                               event.volume,
                               true);
        }
        catch (const std::exception&)
        {
            // An unreadable history bar is left out of both the indicators and the file.
        }
    }

    void SessionBot::write_progress()
    {
        run_file_->write("running");
    }

    BarReport SessionBot::on_bar(const hft_system::OhlcvBar& bar)
    {
        BarReport report;
        report.label = bar.label;

        std::optional<hft_system::MarketEvent> event;
        try
        {
            event.emplace(to_market_event(settings_.trading_symbol, bar));
        }
        catch (const std::exception&)
        {
            report.actions.push_back("skipped: unreadable bar");
            return report;
        }
        const std::size_t index = run_file_->add_bar(bar.start_epoch_seconds,
                                                     event->open,
                                                     event->high,
                                                     event->low,
                                                     event->close,
                                                     event->volume,
                                                     false);

        auto close = Paise::parse_rupees(bar.close);
        if (close.is_err())
        {
            report.actions.push_back(
                "not traded: close '" + bar.close + "' is not a price in paise");
            run_file_->write("running");
            return report;
        }
        report.close = close.value();

        // With no live quote (replay, rehearsal), the paper broker fills against the last
        // close, stamped when the bar ended.
        if (prices_)
        {
            const Instant bar_end = Instant{std::chrono::seconds{bar.start_epoch_seconds}} +
                                    std::chrono::minutes{settings_.interval_minutes};
            prices_->set(settings_.trading_symbol, close.value(), bar_end);
        }

        // 1. What happened to the order already working.
        track_working_order(index, report);

        // 2. What the backtester says about this bar, acted on at once.
        for (const hft_system::Signal& signal : engine_->on_bar(*event))
        {
            act_on(signal, index, close.value(), report);
        }

        // 3. The books after this bar.
        auto view = account();
        if (view.is_ok())
        {
            report.cash    = view.value().cash;
            report.holding = view.value().holding;
            report.equity  = view.value().cash + close.value() * view.value().holding;
            equity_curve_.push_back(rupees(report.equity));
            run_file_->set_bar_state(index,
                                     rupees(report.equity),
                                     rupees(report.cash),
                                     static_cast<double>(report.holding));
            run_file_->set_open_position(static_cast<double>(report.holding));
        }
        else
        {
            report.actions.push_back("could not read the account: " + view.error().describe());
        }
        run_file_->write("running");
        return report;
    }

    void SessionBot::track_working_order(std::size_t bar,
                                         BarReport&  report)
    {
        if (!working_)
        {
            return;
        }
        auto status = broker_->get_order_status(working_->id);
        if (status.is_err())
        {
            report.actions.push_back(
                "could not read order " + working_->id + ": " + status.error().describe());
            return;
        }
        record_fills(status.value(), bar, report);
        if (!working_)
        {
            return;  // record_fills saw it through to a close
        }

        const BrokerOrder& order = status.value();
        if (is_terminal(order.state))
        {
            if (order.state != OrderState::FILLED)
            {
                run_file_->add_event({bar,
                                      "cancelled",
                                      direction(working_->side),
                                      static_cast<double>(order.remaining_quantity()),
                                      rupees(working_->limit),
                                      std::nullopt,
                                      order.status_message});
                report.actions.push_back("order ended unfilled: " + order.status_message);
            }
            working_.reset();
            return;
        }

        if (++working_->bars_waited >= settings_.order_timeout_bars)
        {
            broker_->cancel_order(working_->id);
            const std::string why =
                "not filled within " + std::to_string(settings_.order_timeout_bars) + " bars";
            run_file_->add_event({bar,
                                  "cancelled",
                                  direction(working_->side),
                                  static_cast<double>(order.remaining_quantity()),
                                  rupees(working_->limit),
                                  std::nullopt,
                                  why});
            report.actions.push_back("cancelled: " + why);
            working_.reset();
        }
    }

    void SessionBot::record_fills(const BrokerOrder& order,
                                  std::size_t        bar,
                                  BarReport&         report)
    {
        const std::int64_t quantity = order.filled_quantity - working_->filled;
        if (quantity <= 0)
        {
            return;
        }

        // The price of just the new fills, from the order's running average.
        const Paise total_value = order.average_fill_price * order.filled_quantity;
        const Paise value       = total_value - working_->filled_value;
        const Paise price       = value.divided_by(quantity, Rounding::NEAREST_HALF_UP);
        working_->filled        = order.filled_quantity;
        working_->filled_value  = total_value;

        const Side  side    = working_->side;
        auto        costs   = cost_model_.compute(side, price, quantity);
        const Paise charges = costs.is_ok() ? costs.value().total_charges() : Paise::zero();
        run_file_->add_event({bar,
                              "fill",
                              direction(side),
                              static_cast<double>(quantity),
                              rupees(price),
                              rupees(charges)});
        report.actions.push_back(std::string(side == Side::BUY ? "bought " : "sold ") +
                                 std::to_string(quantity) +
                                 " at " +
                                 price.to_string() +
                                 " (costs " +
                                 charges.to_string() +
                                 ")");

        // A round trip runs from the first buy to the sell that empties the position. Its
        // P&L is what the sells brought in less what the buys cost, every fee included.
        if (side == Side::BUY)
        {
            if (!open_trade_)
            {
                open_trade_ = OpenTrade{bar};
            }
            open_trade_->bought       += quantity;
            open_trade_->bought_value += value;
            open_trade_->invested     += costs.is_ok() ? costs.value().net_debit_for_buy() : value;
        }
        else if (open_trade_)
        {
            open_trade_->sold       += quantity;
            open_trade_->sold_value += value;
            open_trade_->proceeds   += costs.is_ok() ? costs.value().net_credit_for_sell() : value;
            if (open_trade_->sold >= open_trade_->bought)
            {
                const Paise pnl = open_trade_->proceeds - open_trade_->invested;
                trades_.push_back({open_trade_->entry_bar,
                                   bar,
                                   hft_system::OrderDirection::BUY,
                                   static_cast<double>(open_trade_->bought),
                                   rupees(open_trade_->bought_value.divided_by(
                                       open_trade_->bought, Rounding::NEAREST_HALF_UP)),
                                   rupees(open_trade_->sold_value.divided_by(
                                       open_trade_->sold, Rounding::NEAREST_HALF_UP)),
                                   rupees(pnl)});
                trade_pnls_.push_back(rupees(pnl));
                run_file_->set_trades(trades_);
                report.actions.push_back(
                    "trade closed: P&L " + pnl.to_string() + " after all costs");
                open_trade_.reset();
            }
        }

        if (order.filled_quantity >= working_->quantity)
        {
            working_.reset();
        }
    }

    void SessionBot::reject(std::size_t        bar,
                            Side               side,
                            const std::string& why,
                            BarReport&         report)
    {
        run_file_->add_event(
            {bar, "rejected", direction(side), std::nullopt, std::nullopt, std::nullopt, why});
        report.actions.push_back("not taken: " + why);
    }

    std::string SessionBot::order_reference(Side side) const
    {
        // S + yymmdd + hhmm + B/S + sequence + symbol: unique per order in a session, 8-20
        // alphanumeric characters as the broker requires.
        const Instant      now  = clock_->now();
        const IstDate      date = ist_date_of(now);
        const IstTimeOfDay time = ist_time_of(now);
        char               text[24];
        std::snprintf(text,
                      sizeof(text),
                      "S%02d%02d%02d%02d%02d%c%02d",
                      date.year % 100,
                      date.month,
                      date.day,
                      time.hour,
                      time.minute,
                      side == Side::BUY ? 'B' : 'S',
                      order_sequence_ % 100);
        std::string reference = text;
        for (char c : settings_.trading_symbol)
        {
            if (reference.size() >= 18)
            {
                break;
            }
            if (std::isalnum(static_cast<unsigned char>(c)))
            {
                reference += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
        }
        return reference;
    }

    void SessionBot::act_on(const hft_system::Signal& signal,
                            std::size_t               bar,
                            Paise                     close,
                            BarReport&                report)
    {
        const Side side = signal.side == hft_system::OrderDirection::BUY ? Side::BUY : Side::SELL;
        run_file_->add_event({bar, "signal", signal.side});
        report.actions.push_back(side == Side::BUY ? "BUY signal" : "SELL signal");

        if (working_)
        {
            reject(bar, side, "an earlier order is still working", report);
            return;
        }
        auto view = account();
        if (view.is_err())
        {
            reject(bar, side, "could not read the account: " + view.error().describe(), report);
            return;
        }

        // A marketable limit: past the last price by the band, then onto the tick grid.
        const Paise band  = apply_rate(close, settings_.limit_band, Rounding::DOWN);
        auto        limit = snap_to_tick(side == Side::BUY ? close + band : close - band,
                                         config_.instrument.tick_size,
                                         side == Side::BUY ? Rounding::DOWN : Rounding::UP);
        if (limit.is_err())
        {
            reject(bar, side, "no valid limit price: " + limit.error().describe(), report);
            return;
        }

        std::int64_t quantity = 0;
        if (side == Side::BUY)
        {
            // Whole shares whose cost, every fee included, fits the cash and the capital cap.
            const Paise budget     = std::min(view.value().cash, config_.risk.capital_cap);
            auto        affordable = cost_model_.max_affordable_buy_quantity(limit.value(), budget);
            quantity               = affordable.is_ok() ? affordable.value() : 0;
            if (quantity == 0)
            {
                reject(bar,
                       side,
                       "cannot afford one share at " + limit.value().to_string() + " with fees",
                       report);
                return;
            }
        }
        else
        {
            quantity = view.value().sellable;
            if (quantity == 0)
            {
                reject(bar, side, "nothing held to sell", report);
                return;
            }
        }

        PlaceLimitOrderRequest request;
        request.trading_symbol     = settings_.trading_symbol;
        request.side               = side;
        request.quantity           = quantity;
        request.limit_price        = limit.value();
        request.order_reference_id = order_reference(side);

        GuardContext context;
        context.config     = &config_;
        context.cost_model = &cost_model_;
        context.now        = clock_->now();
        context.today      = ist_date_of(context.now);
        context.request    = request;
        if (auto ltp = broker_->get_ltp(settings_.trading_symbol); ltp.is_ok())
        {
            context.ltp = ltp.value();
        }
        if (auto orders = broker_->get_orders_today(); orders.is_ok())
        {
            context.orders_today = orders.value();
        }
        context.available_funds          = view.value().cash;
        context.settled_holding_quantity = view.value().sellable;
        context.total_holding_quantity   = view.value().holding;
        context.equity                   = view.value().cash + close * view.value().holding;
        context.kill_file                = settings_.kill_file;

        const auto outcome = guards_.run(context);
        if (!outcome.allowed)
        {
            std::string why;
            for (const Verdict* rejection : outcome.rejections())
            {
                why += (why.empty() ? "" : "; ") + rejection->guard_name + ": " + rejection->reason;
            }
            reject(bar, side, why, report);
            return;
        }

        auto placed = broker_->place_limit_order(request);
        if (placed.is_err())
        {
            reject(bar, side, "the broker refused it: " + placed.error().describe(), report);
            return;
        }
        ++order_sequence_;
        working_ = WorkingOrder{placed.value(), side, quantity, limit.value()};
        run_file_->add_event(
            {bar, "order", signal.side, static_cast<double>(quantity), rupees(limit.value())});
        report.actions.push_back(std::string("order: ") +
                                 (side == Side::BUY ? "buy " : "sell ") +
                                 std::to_string(quantity) +
                                 " at limit " +
                                 limit.value().to_string());

        // Paper fills can happen on the spot; anything left is followed on later bars.
        auto status = broker_->get_order_status(working_->id);
        if (status.is_ok())
        {
            record_fills(status.value(), bar, report);
            if (working_ && is_terminal(status.value().state))
            {
                run_file_->add_event({bar,
                                      "cancelled",
                                      signal.side,
                                      static_cast<double>(status.value().remaining_quantity()),
                                      rupees(limit.value()),
                                      std::nullopt,
                                      status.value().status_message});
                report.actions.push_back("order ended unfilled: " + status.value().status_message);
                working_.reset();
            }
        }
    }

    std::map<std::string,
             double>
    SessionBot::finish(const std::string& status,
                       const std::string& note)
    {
        const std::size_t last_bar = run_file_->bar_count() > 0 ? run_file_->bar_count() - 1 : 0;
        if (working_)
        {
            broker_->cancel_order(working_->id);
            run_file_->add_event({last_bar,
                                  "cancelled",
                                  direction(working_->side),
                                  static_cast<double>(working_->quantity - working_->filled),
                                  rupees(working_->limit),
                                  std::nullopt,
                                  "the session ended"});
            working_.reset();
        }

        const auto metrics =
            hft_system::performance_report(equity_curve_, trade_pnls_, settings_.bars_per_year);
        run_file_->set_trades(trades_);
        run_file_->set_metrics(metrics);
        if (auto view = account(); view.is_ok())
        {
            run_file_->set_open_position(static_cast<double>(view.value().holding));
        }
        run_file_->write(status, note);
        return metrics;
    }

}  // namespace hft_system::live
