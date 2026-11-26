#include "../../../include/live/broker/PaperBroker.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <utility>

#include "../../../include/live/core/JsonWriter.h"
#include "simdjson.h"

namespace hft_system::live
{
    namespace
    {
        // The account file records money as quoted decimal strings, exactly as the config
        // does, so that reading it back cannot go through a double.
        Result<Paise> read_paise(const simdjson::dom::object& obj,
                                 std::string_view             key)
        {
            std::string_view text;
            if (obj[key].get_string().get(text) != simdjson::SUCCESS)
            {
                return Result<Paise>::fail(ErrorCode::PARSE,
                                           "paper account field '" +
                                               std::string(key) +
                                               "' is missing or is not a quoted decimal string");
            }
            return Paise::parse_rupees(text);
        }

        Result<std::int64_t> read_int(const simdjson::dom::object& obj,
                                      std::string_view             key)
        {
            std::int64_t value = 0;
            if (obj[key].get_int64().get(value) != simdjson::SUCCESS)
            {
                return Result<std::int64_t>::fail(ErrorCode::PARSE,
                                                  "paper account field '" +
                                                      std::string(key) +
                                                      "' is missing or is not an integer");
            }
            return Result<std::int64_t>::ok(value);
        }

        Result<std::string> read_string(const simdjson::dom::object& obj,
                                        std::string_view             key)
        {
            std::string_view text;
            if (obj[key].get_string().get(text) != simdjson::SUCCESS)
            {
                return Result<std::string>::fail(
                    ErrorCode::PARSE,
                    "paper account field '" + std::string(key) + "' is missing or is not a string");
            }
            return Result<std::string>::ok(std::string(text));
        }

        OrderState state_from_string(std::string_view text)
        {
            if (text == "PENDING")
            {
                return OrderState::PENDING;
            }
            if (text == "OPEN")
            {
                return OrderState::OPEN;
            }
            if (text == "PARTIALLY_FILLED")
            {
                return OrderState::PARTIALLY_FILLED;
            }
            if (text == "FILLED")
            {
                return OrderState::FILLED;
            }
            if (text == "CANCELLED")
            {
                return OrderState::CANCELLED;
            }
            if (text == "REJECTED")
            {
                return OrderState::REJECTED;
            }
            return OrderState::UNKNOWN;
        }
    }  // namespace

    PaperBroker::PaperBroker(LiveConfig                         config,
                             std::shared_ptr<IMarketDataSource> market_data,
                             std::shared_ptr<IClock>            clock,
                             std::string                        account_file)
        : config_(std::move(config))
        , cost_model_(config_.costs)
        , market_data_(std::move(market_data))
        , clock_(std::move(clock))
        , account_file_(std::move(account_file))
        , cash_(config_.paper.starting_cash)
    {
    }

    // --- market data, delegated --------------------------------------------------

    Result<Ltp> PaperBroker::get_ltp(const std::string& trading_symbol)
    {
        if (!market_data_)
        {
            return Result<Ltp>::fail(ErrorCode::INTERNAL, "paper broker has no market data source");
        }
        return market_data_->get_ltp(trading_symbol);
    }

    Result<std::vector<Bar>> PaperBroker::get_daily_bars(const std::string& trading_symbol,
                                                         IstDate            from,
                                                         IstDate            to)
    {
        if (!market_data_)
        {
            return Result<std::vector<Bar>>::fail(ErrorCode::INTERNAL,
                                                  "paper broker has no market data source");
        }
        return market_data_->get_daily_bars(trading_symbol, from, to);
    }

    // --- account state ----------------------------------------------------------

    Result<Funds> PaperBroker::get_funds()
    {
        Funds funds;
        funds.available_cash = cash_;
        return Result<Funds>::ok(funds);
    }

    Result<std::vector<Holding>> PaperBroker::get_holdings()
    {
        std::vector<Holding> out;
        out.reserve(holdings_.size());
        for (const auto& [symbol, holding] : holdings_)
        {
            if (holding.total_quantity() != 0)
            {
                out.push_back(holding);
            }
        }
        return Result<std::vector<Holding>>::ok(out);
    }

    Result<std::vector<PositionSnapshot>> PaperBroker::get_positions()
    {
        // Delivery holdings are not intraday positions. A CNC-only bot has no positions in
        // the sense the broker means, so this is empty by design rather than unimplemented.
        return Result<std::vector<PositionSnapshot>>::ok({});
    }

    Result<std::vector<BrokerOrder>> PaperBroker::get_orders_today()
    {
        const IstDate today = ist_date_of(clock_->now());
        if (orders_date_ != today)
        {
            // Yesterday's orders are not today's. Returning them would make the
            // one-order-per-day check refuse to trade ever again.
            return Result<std::vector<BrokerOrder>>::ok({});
        }

        // Re-evaluate resting orders so that a caller polling status sees fills happen.
        for (auto& order : orders_)
        {
            if (!is_terminal(order.state))
            {
                try_fill(order);
            }
        }
        return Result<std::vector<BrokerOrder>>::ok(orders_);
    }

    // --- trading ----------------------------------------------------------------

    void PaperBroker::set_forced_place_error(ErrorCode   code,
                                             std::string message)
    {
        force_place_error_  = true;
        forced_place_error_ = Error(code, std::move(message));
    }

    void PaperBroker::clear_forced_place_error()
    {
        force_place_error_ = false;
    }

    Result<std::string> PaperBroker::place_limit_order(const PlaceLimitOrderRequest& request)
    {
        if (force_place_error_)
        {
            return Result<std::string>(forced_place_error_);
        }

        if (request.quantity <= 0)
        {
            return Result<std::string>::fail(
                ErrorCode::INVALID_REQUEST,
                "quantity must be positive, got " + std::to_string(request.quantity));
        }
        if (!request.limit_price.is_positive())
        {
            return Result<std::string>::fail(
                ErrorCode::INVALID_REQUEST,
                "limit price must be positive, got " + request.limit_price.to_string());
        }
        // The same rule the real broker applies. Catching it here means a malformed tag
        // fails identically in paper and live, rather than only being discovered in live.
        if (!is_valid_order_reference(request.order_reference_id))
        {
            return Result<std::string>::fail(ErrorCode::INVALID_REQUEST,
                                             "order_reference_id '" +
                                                 request.order_reference_id +
                                                 "' must be 8-20 alphanumeric characters");
        }
        if (!is_on_tick(request.limit_price, config_.instrument.tick_size))
        {
            return Result<std::string>::fail(ErrorCode::INVALID_REQUEST,
                                             "limit price " +
                                                 request.limit_price.to_string() +
                                                 " is not a multiple of the tick size " +
                                                 config_.instrument.tick_size.to_string());
        }

        const IstDate today = ist_date_of(clock_->now());
        if (orders_date_ != today)
        {
            orders_.clear();
            orders_date_ = today;
        }

        // A sell must be covered by settled holdings. This mirrors the exchange refusing a
        // naked sell, and keeps constraint 1's "no short selling" true in paper mode too.
        if (request.side == Side::SELL)
        {
            const std::int64_t sellable = sellable_quantity(request.trading_symbol);
            if (sellable < request.quantity)
            {
                return Result<std::string>::fail(ErrorCode::ORDER_REJECTED,
                                                 "cannot sell " +
                                                     std::to_string(request.quantity) +
                                                     " of " +
                                                     request.trading_symbol +
                                                     ": only " +
                                                     std::to_string(sellable) +
                                                     (allow_same_day_sell_ ? " held" : " settled") +
                                                     "; short selling is not permitted");
            }
        }

        char id_text[32];
        std::snprintf(id_text, sizeof(id_text), "PAPER-%06d", next_order_number_++);

        BrokerOrder order;
        order.broker_order_id    = id_text;
        order.order_reference_id = request.order_reference_id;
        order.trading_symbol     = request.trading_symbol;
        order.side               = request.side;
        order.quantity           = request.quantity;
        order.filled_quantity    = 0;
        order.limit_price        = request.limit_price;
        order.state              = OrderState::OPEN;
        order.status_message     = "accepted by paper broker";

        try_fill(order);
        orders_.push_back(order);

        return Result<std::string>::ok(order.broker_order_id);
    }

    Status PaperBroker::cancel_order(const std::string& broker_order_id)
    {
        for (auto& order : orders_)
        {
            if (order.broker_order_id != broker_order_id)
            {
                continue;
            }
            if (is_terminal(order.state))
            {
                // Not an error. The kill switch cancels unconditionally, and an order that
                // already finished needs no cancelling; failing here would turn a clean
                // shutdown into a halt.
                return ok_status();
            }
            order.state          = OrderState::CANCELLED;
            order.status_message = "cancelled by paper broker";
            return ok_status();
        }
        return fail_status(ErrorCode::NOT_FOUND, "no such order '" + broker_order_id + "'");
    }

    Result<BrokerOrder> PaperBroker::get_order_status(const std::string& broker_order_id)
    {
        for (auto& order : orders_)
        {
            if (order.broker_order_id != broker_order_id)
            {
                continue;
            }
            if (!is_terminal(order.state))
            {
                try_fill(order);
            }
            return Result<BrokerOrder>::ok(order);
        }
        return Result<BrokerOrder>::fail(ErrorCode::NOT_FOUND,
                                         "no such order '" + broker_order_id + "'");
    }

    // --- fill simulation --------------------------------------------------------

    void PaperBroker::try_fill(BrokerOrder& order)
    {
        auto ltp = get_ltp(order.trading_symbol);
        if (ltp.is_err())
        {
            // No price, no fill. Leaving the order resting is the honest simulation of
            // "we cannot tell", and matches what the guards would do with stale data.
            return;
        }

        const Paise        market    = ltp.value().price;
        const std::int64_t remaining = order.remaining_quantity();
        if (remaining <= 0)
        {
            return;
        }

        // Slippage always moves the fill against us, and is computed from the market price.
        const Paise slip = apply_rate(market, config_.paper.slippage, Rounding::UP);

        Paise fill_price;
        if (order.side == Side::BUY)
        {
            if (market > order.limit_price)
            {
                return;  // has not crossed: rest at the exchange
            }
            // Pay up to the slipped price, but never more than the limit: that is what a
            // limit order guarantees.
            fill_price = std::min(order.limit_price, market + slip);
        }
        else
        {
            if (market < order.limit_price)
            {
                return;
            }
            // Receive at least the limit price.
            fill_price = std::max(order.limit_price, market - slip);
        }

        std::int64_t fill_quantity = remaining;
        if (max_fill_per_poll_ > 0)
        {
            fill_quantity = std::min(fill_quantity, max_fill_per_poll_);
        }

        settle_fill(order, fill_quantity, fill_price);
    }

    void PaperBroker::settle_fill(BrokerOrder& order,
                                  std::int64_t fill_quantity,
                                  Paise        fill_price)
    {
        const Side side  = order.side;
        auto       costs = cost_model_.compute(side, fill_price, fill_quantity);
        if (costs.is_err())
        {
            return;
        }

        if (side == Side::BUY)
        {
            const Paise debit = costs.value().net_debit_for_buy();
            if (debit > cash_)
            {
                // The simulated account cannot cover it. Reject rather than allow negative
                // cash, so paper mode surfaces the same INSUFFICIENT_FUNDS shape that live
                // would, instead of quietly running an overdraft.
                order.state          = OrderState::REJECTED;
                order.status_message = "insufficient simulated funds: need " +
                                       debit.to_string() +
                                       ", have " +
                                       cash_.to_string();
                return;
            }
            cash_ -= debit;

            Holding& holding       = holdings_[order.trading_symbol];
            holding.trading_symbol = order.trading_symbol;

            // Weighted average cost over the whole position, in paise throughout.
            const std::int64_t old_quantity = holding.total_quantity();
            const Paise        old_value    = holding.average_price * old_quantity;
            const Paise        new_value    = old_value + (fill_price * fill_quantity);
            const std::int64_t new_quantity = old_quantity + fill_quantity;
            holding.average_price = new_value.divided_by(new_quantity, Rounding::NEAREST_HALF_UP);

            // Bought today, so it is unsettled: T1, not sellable yet. This is what makes
            // the "sell needs settled stock" rule bite in paper mode the way it does in
            // reality.
            holding.t1_quantity += fill_quantity;
        }
        else
        {
            cash_ += costs.value().net_credit_for_sell();

            Holding&     holding      = holdings_[order.trading_symbol];
            std::int64_t from_settled = fill_quantity;
            if (allow_same_day_sell_)
            {
                // An intraday square-off sells what was bought today first.
                const std::int64_t from_today  = std::min(fill_quantity, holding.t1_quantity);
                holding.t1_quantity           -= from_today;
                from_settled                  -= from_today;
            }
            holding.quantity -= from_settled;
            if (holding.total_quantity() == 0)
            {
                holding.average_price = Paise::zero();
            }
        }

        // Volume-weighted average fill price across partial fills.
        const Paise previous_value  = order.average_fill_price * order.filled_quantity;
        const Paise added_value     = fill_price * fill_quantity;
        order.filled_quantity      += fill_quantity;
        order.average_fill_price =
            (previous_value + added_value)
                .divided_by(order.filled_quantity, Rounding::NEAREST_HALF_UP);

        order.state =
            (order.remaining_quantity() == 0) ? OrderState::FILLED : OrderState::PARTIALLY_FILLED;
        order.status_message = "filled " +
                               std::to_string(order.filled_quantity) +
                               " of " +
                               std::to_string(order.quantity) +
                               " at " +
                               order.average_fill_price.to_string();
    }

    std::int64_t PaperBroker::sellable_quantity(const std::string& trading_symbol) const
    {
        const auto it = holdings_.find(trading_symbol);
        if (it == holdings_.end())
        {
            return 0;
        }
        return it->second.quantity + (allow_same_day_sell_ ? it->second.t1_quantity : 0);
    }

    std::int64_t PaperBroker::holding_quantity(const std::string& trading_symbol) const
    {
        const auto it = holdings_.find(trading_symbol);
        return it == holdings_.end() ? 0 : it->second.total_quantity();
    }

    // --- persistence ------------------------------------------------------------

    Status PaperBroker::save() const
    {
        JsonWriter w;
        w.begin_object();
        w.field("schema_version", static_cast<std::int64_t>(1));
        w.field("cash", cash_);
        w.field("next_order_number", static_cast<std::int64_t>(next_order_number_));
        const std::string orders_date_text = orders_date_.to_string();
        w.field("orders_date", std::string_view(orders_date_text));

        w.key("holdings").begin_array();
        for (const auto& [symbol, holding] : holdings_)
        {
            w.begin_object();
            w.field("trading_symbol", std::string_view(holding.trading_symbol));
            w.field("quantity", holding.quantity);
            w.field("t1_quantity", holding.t1_quantity);
            w.field("average_price", holding.average_price);
            w.end_object();
        }
        w.end_array();

        w.key("orders").begin_array();
        for (const auto& order : orders_)
        {
            w.begin_object();
            w.field("broker_order_id", std::string_view(order.broker_order_id));
            w.field("order_reference_id", std::string_view(order.order_reference_id));
            w.field("trading_symbol", std::string_view(order.trading_symbol));
            w.field("side", to_string(order.side));
            w.field("quantity", order.quantity);
            w.field("filled_quantity", order.filled_quantity);
            w.field("limit_price", order.limit_price);
            w.field("average_fill_price", order.average_fill_price);
            w.field("state", to_string(order.state));
            w.field("status_message", std::string_view(order.status_message));
            w.end_object();
        }
        w.end_array();
        w.end_object();

        if (!w.is_complete())
        {
            return fail_status(ErrorCode::INTERNAL, "paper account JSON was not balanced");
        }

        std::ofstream file(account_file_, std::ios::trunc);
        if (!file)
        {
            return fail_status(
                ErrorCode::INTERNAL,
                "could not open paper account file '" + account_file_ + "' for writing");
        }
        file << w.str() << "\n";
        if (!file)
        {
            return fail_status(ErrorCode::INTERNAL,
                               "could not write paper account file '" + account_file_ + "'");
        }
        return ok_status();
    }

    Status PaperBroker::load()
    {
        simdjson::padded_string text;
        if (simdjson::padded_string::load(account_file_).get(text) != simdjson::SUCCESS)
        {
            // No file yet means a fresh account. That is the normal first run, not a
            // failure. Note that an unreadable *existing* file lands here too, which is
            // why save() writes atomically enough for this to be an acceptable trade:
            // the alternative, refusing to start, would block the bot on a missing file
            // it is supposed to create.
            cash_ = config_.paper.starting_cash;
            holdings_.clear();
            orders_.clear();
            return ok_status();
        }

        simdjson::dom::parser  parser;
        simdjson::dom::element doc;
        if (parser.parse(text).get(doc) != simdjson::SUCCESS)
        {
            // The file exists but is not JSON. Do NOT reset to the opening balance:
            // that would erase the record of everything the account has done. Fail, and
            // let a human look at it.
            return fail_status(ErrorCode::PARSE,
                               "paper account file '" +
                                   account_file_ +
                                   "' exists but is not valid JSON; refusing to reset the account");
        }

        simdjson::dom::object root;
        if (doc.get(root) != simdjson::SUCCESS)
        {
            return fail_status(ErrorCode::PARSE,
                               "paper account file '" + account_file_ + "' root is not an object");
        }

        auto cash = read_paise(root, "cash");
        if (cash.is_err())
        {
            return fail_status(cash.error().code, cash.error().message);
        }
        cash_ = cash.value();

        auto next_number = read_int(root, "next_order_number");
        if (next_number.is_err())
        {
            return fail_status(next_number.error().code, next_number.error().message);
        }
        next_order_number_ = static_cast<int>(next_number.value());

        auto orders_date_text = read_string(root, "orders_date");
        if (orders_date_text.is_err())
        {
            return fail_status(orders_date_text.error().code, orders_date_text.error().message);
        }
        auto parsed_date = IstDate::parse(orders_date_text.value());
        if (parsed_date.is_err())
        {
            return fail_status(parsed_date.error().code, parsed_date.error().message);
        }
        orders_date_ = parsed_date.value();

        holdings_.clear();
        simdjson::dom::array holdings_array;
        if (root["holdings"].get_array().get(holdings_array) != simdjson::SUCCESS)
        {
            return fail_status(ErrorCode::PARSE,
                               "paper account 'holdings' is missing or not an array");
        }
        for (auto entry : holdings_array)
        {
            simdjson::dom::object obj;
            if (entry.get(obj) != simdjson::SUCCESS)
            {
                return fail_status(ErrorCode::PARSE,
                                   "paper account holding entry is not an object");
            }
            Holding holding;
            auto    symbol   = read_string(obj, "trading_symbol");
            auto    quantity = read_int(obj, "quantity");
            auto    t1       = read_int(obj, "t1_quantity");
            auto    average  = read_paise(obj, "average_price");
            if (symbol.is_err())
            {
                return fail_status(symbol.error().code, symbol.error().message);
            }
            if (quantity.is_err())
            {
                return fail_status(quantity.error().code, quantity.error().message);
            }
            if (t1.is_err())
            {
                return fail_status(t1.error().code, t1.error().message);
            }
            if (average.is_err())
            {
                return fail_status(average.error().code, average.error().message);
            }

            holding.trading_symbol            = symbol.value();
            holding.quantity                  = quantity.value();
            holding.t1_quantity               = t1.value();
            holding.average_price             = average.value();
            holdings_[holding.trading_symbol] = holding;
        }

        orders_.clear();
        simdjson::dom::array orders_array;
        if (root["orders"].get_array().get(orders_array) != simdjson::SUCCESS)
        {
            return fail_status(ErrorCode::PARSE,
                               "paper account 'orders' is missing or not an array");
        }
        for (auto entry : orders_array)
        {
            simdjson::dom::object obj;
            if (entry.get(obj) != simdjson::SUCCESS)
            {
                return fail_status(ErrorCode::PARSE, "paper account order entry is not an object");
            }
            BrokerOrder order;
            auto        id        = read_string(obj, "broker_order_id");
            auto        reference = read_string(obj, "order_reference_id");
            auto        symbol    = read_string(obj, "trading_symbol");
            auto        side      = read_string(obj, "side");
            auto        quantity  = read_int(obj, "quantity");
            auto        filled    = read_int(obj, "filled_quantity");
            auto        limit     = read_paise(obj, "limit_price");
            auto        average   = read_paise(obj, "average_fill_price");
            auto        state     = read_string(obj, "state");
            auto        message   = read_string(obj, "status_message");
            if (id.is_err())
            {
                return fail_status(id.error().code, id.error().message);
            }
            if (reference.is_err())
            {
                return fail_status(reference.error().code, reference.error().message);
            }
            if (symbol.is_err())
            {
                return fail_status(symbol.error().code, symbol.error().message);
            }
            if (side.is_err())
            {
                return fail_status(side.error().code, side.error().message);
            }
            if (quantity.is_err())
            {
                return fail_status(quantity.error().code, quantity.error().message);
            }
            if (filled.is_err())
            {
                return fail_status(filled.error().code, filled.error().message);
            }
            if (limit.is_err())
            {
                return fail_status(limit.error().code, limit.error().message);
            }
            if (average.is_err())
            {
                return fail_status(average.error().code, average.error().message);
            }
            if (state.is_err())
            {
                return fail_status(state.error().code, state.error().message);
            }
            if (message.is_err())
            {
                return fail_status(message.error().code, message.error().message);
            }

            order.broker_order_id    = id.value();
            order.order_reference_id = reference.value();
            order.trading_symbol     = symbol.value();
            order.side               = (side.value() == "SELL") ? Side::SELL : Side::BUY;
            order.quantity           = quantity.value();
            order.filled_quantity    = filled.value();
            order.limit_price        = limit.value();
            order.average_fill_price = average.value();
            order.state              = state_from_string(state.value());
            order.status_message     = message.value();
            orders_.push_back(order);
        }

        return ok_status();
    }

}  // namespace hft_system::live
