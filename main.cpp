#include "include/execution.hpp"
#include "include/portfolio.hpp"
#include "include/replay.hpp"
#include "include/strategy.hpp"
#include "include/types.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

int main() {
    const std::string msg_path  = "data/AMZN_2012-06-21_34200000_57600000_message_5.csv";
    const std::string book_path = "data/AMZN_2012-06-21_34200000_57600000_orderbook_5.csv";

    SimConfig config;
    LobsterReplay replay(msg_path, book_path, config.usd_to_inr);
    if (!replay.is_open()) {
        std::cerr << "ERROR: Could not open LOBSTER data files in data/ folder.\n";
        return 1;
    }

    // Peek the first valid BBO to calculate opening AMZN share price in INR
    Message           peek_msg;
    OrderBookSnapshot peek_book;
    double            initial_share_inr = 20778.52;
    while (replay.next(peek_msg, peek_book)) {
        if (peek_book.has_valid_bbo()) {
            initial_share_inr = peek_book.mid_price_ticks() / TICKS_PER_INR;
            break;
        }
    }
    replay.reset(); // Rewind streams to tick 0 before starting the real replay

    // =========================================================================
    // Interactive User Configuration (All Amounts in INR)
    // =========================================================================
    std::cout << std::fixed << std::setprecision(2);
    std::cout << "=== MarketPulse Step 4 Configuration (INR) ===\n";
    std::cout << "Note: 1 AMZN share costs ~INR " << initial_share_inr
              << " (@ 1 USD = INR " << config.usd_to_inr << ")\n";

    // Prompt 1: Starting Cash
    std::cout << "Enter starting cash in INR (e.g. 50000 or 1000000): ";
    if (!(std::cin >> config.starting_cash_inr) || config.starting_cash_inr <= 0.0) {
        std::cerr << "Invalid starting cash. Exiting.\n";
        return 1;
    }

    // Auto-size max inventory with a 10% price-swing safety buffer
    int64_t auto_max_inv = std::max<int64_t>(
        1, static_cast<int64_t>((config.starting_cash_inr * 0.90) / initial_share_inr));

    // Prompt 2: Max Inventory Cap
    int64_t user_max_inv = 0;
    std::cout << "Enter max inventory shares (or 0 to auto-set to " << auto_max_inv << " shares): ";
    if (!(std::cin >> user_max_inv) || user_max_inv <= 0) {
        config.max_inventory = auto_max_inv;
    } else {
        config.max_inventory = user_max_inv;
    }

    // Prompt 3: Minimum Profit Floor per Share
    double min_profit_inr = 0.0;
    std::cout << "Enter minimum profit per share in INR (e.g. 1.0 or 5.0; 0 to disable): ";
    if (!(std::cin >> min_profit_inr) || min_profit_inr < 0.0) {
        min_profit_inr = 0.0;
    }
    config.min_profit_ticks = static_cast<int64_t>(std::llround(min_profit_inr * TICKS_PER_INR));

   
    // =========================================================================
    // Initialize Modular Engine Components
    // =========================================================================
    Portfolio         portfolio(config);
    ExecutionEngine   engine(config);
    SimpleMarketMaker strategy(config);

    Message           msg;
    OrderBookSnapshot book;
    OrderBookSnapshot last_valid_book;

    uint64_t tick_count          = 0;
    uint64_t total_market_volume = 0;

    // PnL X-Ray diagnostic counters (Spread Capture vs. Adverse Selection)
    uint64_t trade_fills        = 0;
    uint64_t non_trade_fills    = 0;
    double   spread_capture_inr = 0.0;
    double   buy_value_inr      = 0.0;
    uint64_t buy_shares         = 0;
    double   sell_value_inr     = 0.0;
    uint64_t sell_shares        = 0;

    std::cout << "\nRunning simulation...\n";
    auto start_time = std::chrono::steady_clock::now();

    // =========================================================================
    // Main Tick-by-Tick Replay Loop (Strict No-Lookahead Order)
    // =========================================================================
    while (replay.next(msg, book)) {
        ++tick_count;

        // Track total real visible volume traded on NASDAQ AMZN (Event 4)
        if (msg.event_type == 4) {
            total_market_volume += static_cast<uint64_t>(msg.size);
        }

        // Preserve PRE-trade book for accurate half-spread X-Ray measurement
        OrderBookSnapshot prev_book = last_valid_book;
        if (book.has_valid_bbo()) {
            last_valid_book = book;
        }

        // (A) Match fills on orders placed on EARLIER ticks BEFORE strategy reacts
        auto fills = engine.on_market_tick(msg, book);
        for (const auto& fill : fills) {
            portfolio.on_fill(fill);

            if (msg.event_type == 4) ++trade_fills;
            else ++non_trade_fills;

            double fill_px_inr = static_cast<double>(fill.price) / TICKS_PER_INR;
            if (prev_book.has_valid_bbo()) {
                double pre_mid_inr = prev_book.mid_price_ticks() / TICKS_PER_INR;
                double edge_inr    = (fill.side == Side::BUY)
                    ? (pre_mid_inr - fill_px_inr)
                    : (fill_px_inr - pre_mid_inr);
                spread_capture_inr += edge_inr * static_cast<double>(fill.size);
            }

            if (fill.side == Side::BUY) {
                buy_value_inr += fill_px_inr * static_cast<double>(fill.size);
                buy_shares    += static_cast<uint64_t>(fill.size);
            } else {
                sell_value_inr += fill_px_inr * static_cast<double>(fill.size);
                sell_shares    += static_cast<uint64_t>(fill.size);
            }
        }

        // (B) Update live Mark-to-Market equity & drawdown
        if (book.has_valid_bbo()) {
            portfolio.update_mtm(book);

            // (C) Let strategy observe updated state and emit new quote instructions
            double free_collateral = portfolio.free_collateral_ticks(book);
            auto   requests        = strategy.on_market_data(
                msg,
                book,
                portfolio.inventory(),
                free_collateral,
                engine.active_bid(),
                engine.active_ask(),
                portfolio.avg_entry_price_ticks()
            );

            // (D) Apply new orders/cancels to shadow slots for FUTURE ticks
            engine.apply_requests(requests, book);
        }
    }

    auto end_time   = std::chrono::steady_clock::now();
    double elapsed_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();

    std::cout << "Replayed " << tick_count << " ticks in " << elapsed_ms << " ms.\n";

    // Print main scorecard
    portfolio.print_summary(last_valid_book, total_market_volume, config);

    // Print PnL X-Ray Diagnostic
    double net_pnl_inr       = portfolio.total_pnl_inr(last_valid_book);
    double drift_adverse_inr = net_pnl_inr - spread_capture_inr;
    double avg_buy           = (buy_shares  > 0) ? (buy_value_inr  / static_cast<double>(buy_shares))  : 0.0;
    double avg_sell          = (sell_shares > 0) ? (sell_value_inr / static_cast<double>(sell_shares)) : 0.0;

    std::cout << "\n--- PnL X-Ray Diagnostic ---\n";
    std::cout << "Fills on Trade Ticks   : " << trade_fills
              << " | Non-Trade (Crossed): " << non_trade_fills << "\n";
    std::cout << "Avg Buy Price          : INR " << avg_buy
              << " | Avg Sell Price: INR " << avg_sell << "\n";
    std::cout << "Spread Capture PnL     : INR " << spread_capture_inr << "\n";
    std::cout << "Adverse Selection/Drift: INR " << drift_adverse_inr << "\n";

    return 0;
}