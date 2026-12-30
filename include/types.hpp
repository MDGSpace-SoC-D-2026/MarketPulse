#pragma once

#include <array>
#include <chrono>
#include <cstdint>

// ============================================================================
// Core Constants & Currency Scaling
// ============================================================================
// Fixed USD -> INR conversion applied at data ingestion so every module operates
// exclusively in exact integer INR ticks (1 INR = 10,000 ticks) with zero float drift.
constexpr double DEFAULT_USD_TO_INR = 92.84;
constexpr double TICKS_PER_INR      = 10000.0;
constexpr int    LOBSTER_LEVELS     = 5;

enum class Side { BUY, SELL };

enum class OrderAction { PLACE, CANCEL, MODIFY };

// One price rung of the Level-5 order book
struct PriceLevel {
    int64_t price = 0; // Price in INR ticks (INR * 10,000)
    int64_t size  = 0; // Total shares resting at this price level

    bool is_valid() const { return price > 0 && size > 0; }
};

// Snapshot of the top 5 Bid and top 5 Ask levels at a single tick
struct OrderBookSnapshot {
    std::array<PriceLevel, LOBSTER_LEVELS> bids{};
    std::array<PriceLevel, LOBSTER_LEVELS> asks{};

    // Book is tradeable only when both Best Bid and Best Ask exist and aren't crossed
    bool has_valid_bbo() const {
        return bids[0].is_valid() && asks[0].is_valid() && (bids[0].price < asks[0].price);
    }

    // Mid-price in INR ticks (double avoids integer truncation on odd spreads)
    double mid_price_ticks() const {
        return 0.5 * (static_cast<double>(bids[0].price) + static_cast<double>(asks[0].price));
    }
};

// One row parsed from the LOBSTER message CSV
struct Message {
    std::chrono::nanoseconds timestamp{0}; // Exact nanoseconds after midnight
    int      event_type = 0;               // 1=Add, 2=Cancel, 3=Delete, 4=Exec(vis), 5=Exec(hid)
    uint64_t order_id   = 0;               // Unique LOBSTER order ID (used for FIFO queue in Step 5)
    int64_t  size       = 0;               // Share quantity
    int64_t  price      = 0;               // Price in INR ticks
    int      direction  = 0;               // 1 = Buy limit order, -1 = Sell limit order
};

// Invisible "shadow order" resting in our ExecutionEngine without altering the historical book
struct ShadowOrder {
    uint64_t id             = 0;
    Side     side           = Side::BUY;
    int64_t  price          = 0;     // Resting price in INR ticks
    int64_t  remaining_size = 0;     // Unfilled shares remaining
    int64_t  queue_ahead    = 0;     // Shares ahead of us in line (0 in Step 4 Naive; real depth in Step 5)
    bool     active         = false; // True while resting on the simulated book
};

// Instruction sent from Strategy -> ExecutionEngine
struct OrderRequest {
    OrderAction action = OrderAction::PLACE;
    Side        side   = Side::BUY;
    int64_t     price  = 0;
    int64_t     size   = 0;
};

// Execution confirmation sent from ExecutionEngine -> Portfolio
struct FillEvent {
    uint64_t                 order_id  = 0;
    Side                     side      = Side::BUY;
    int64_t                  price     = 0;
    int64_t                  size      = 0;
    std::chrono::nanoseconds timestamp{0};
    int64_t                  fee_ticks = 0; // 0 in Step 4 Naive mode
};

// Shared simulation switches & risk parameters passed to all modules
struct SimConfig {
    // Realism toggles (Step 4 Naive = all false; flipped on sequentially in Steps 5-7)
    bool enable_queue         = false;
    bool enable_latency       = false;
    bool enable_fees          = false;
    bool enable_partial_fills = false; // false = instant full fill; true = capped by incoming trade size

    // Capital & sizing rules (all money is in INR)
    double  usd_to_inr          = DEFAULT_USD_TO_INR; // 92.84
    double  starting_cash_inr   = 1000000.0;          // Overridden by user input in main.cpp
    bool    allow_shorting      = true;               // true = allow negative inventory with 100% collateral
    int64_t max_order_size      = 19;                 // 10% L1 depth cap calibrated for AMZN
    int64_t max_inventory       = 40;                 // Hard guardrail [-max, +max]; overridden in main.cpp

    // Strategy & risk thresholds (1 INR = 10,000 ticks; 0 = disabled)
    int64_t min_spread_ticks    = 0;           // 0 = quote any spread; e.g. 50000 = INR 5.00 min spread
    int64_t min_profit_ticks    = 10000;       // Overridden by user input in main.cpp
    
    int64_t requote_cooldown_ns = 100'000'000; // 100 ms post-fill cooldown (stops same-ns sweep reloads)
};