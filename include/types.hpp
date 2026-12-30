// "#pragma once" tells the C++ compiler: even if 5 different files #include this header,
// only copy-paste its contents once so you don't get "redefinition" errors.
#pragma once

#include <array>   // Fixed-size array (used for the 5 order book levels)
#include <chrono>  // High-precision time types (nanoseconds)
#include <cmath>   // Math helpers like std::llround()
#include <cstdint> // Exact-size integers like int64_t and uint64_t

// ---------------- GLOBAL CONSTANTS ----------------

// LOBSTER uses these giant fake numbers whenever an order book level is empty.
// "LL" at the end tells C++ this is a 64-bit integer (Long Long).
constexpr int64_t DUMMY_ASK_PRICE    =  9999999999LL;
constexpr int64_t DUMMY_BID_PRICE    = -9999999999LL;

// Why store prices as integers (INR * 10,000) instead of normal decimals (double)?
// In computers, floating-point math has tiny rounding errors (e.g., 0.1 + 0.2 = 0.30000000000000004).
// Over 155,935 ticks, those tiny errors pile up. Integer "ticks" keep cash & prices 100% exact.
constexpr double  TICKS_PER_INR      = 10000.0; // 1 INR = 10,000 ticks (so INR 20,778.52 = 207,785,200 ticks)
constexpr double  DEFAULT_USD_TO_INR = 92.84;   // Fixed exchange rate for the entire project

// Converts a raw LOBSTER price (USD * 10,000) directly into INR ticks (INR * 10,000).
// "inline" lets us safely put a small helper function inside a .hpp header file.
inline int64_t usd_ticks_to_inr_ticks(int64_t usd_ticks) {
    // Never multiply empty-book dummy markers; keep them recognizable as dummy values.
    if (usd_ticks == DUMMY_ASK_PRICE || usd_ticks == DUMMY_BID_PRICE) {
        return usd_ticks;
    }
    // std::llround() rounds to the nearest 64-bit integer instead of chopping off decimals.
    return std::llround(static_cast<double>(usd_ticks) * DEFAULT_USD_TO_INR);
}

// ---------------- ENUMS (Fixed Choices) ----------------

// "enum class" creates a safe type that can ONLY hold these exact named values.
enum class Side { BUY, SELL };
enum class OrderAction { PLACE, CANCEL }; // We will add MODIFY here in Step 5

// ---------------- MARKET DATA STRUCTS ----------------

// Represents one single row (price + total shares waiting) on the order book ladder.
struct PriceLevel {
    int64_t price = 0; // Stored in INR ticks
    int64_t size  = 0; // Number of shares waiting at this price

    // Quick check to verify this level actually has real shares and isn't a LOBSTER dummy row.
    // "const" at the end promises this function only reads data and won't modify the struct.
    bool is_valid() const {
        return size > 0 && price != DUMMY_ASK_PRICE && price != DUMMY_BID_PRICE;
    }
};

// Represents the top 5 Ask levels (sellers) and top 5 Bid levels (buyers) at one moment in time.
struct OrderBookSnapshot {
    std::array<PriceLevel, 5> asks; // asks[0] = Best (lowest) Ask, asks[4] = 5th best Ask
    std::array<PriceLevel, 5> bids; // bids[0] = Best (highest) Bid, bids[4] = 5th best Bid

    // BBO = "Best Bid and Offer". A valid market has real shares on both sides,
    // and the lowest seller (Ask) must be strictly higher than the highest buyer (Bid).
    bool has_valid_bbo() const {
        return bids[0].is_valid() && asks[0].is_valid() && (asks[0].price > bids[0].price);
    }

    // Mid-price = exact halfway point between Best Bid and Best Ask (used to value open shares).
    double mid_price_ticks() const {
        return 0.5 * static_cast<double>(bids[0].price + asks[0].price);
    }
};

// Represents one single row from the LOBSTER message CSV (one historical market event).
struct Message {
    std::chrono::nanoseconds timestamp{0}; // Exact time since midnight in nanoseconds
    int64_t event_type = 0; // 1=New, 2=PartialCancel, 3=Delete, 4=VisibleTrade, 5=HiddenTrade, 6=Cross, 7=Halt
    int64_t order_id   = 0; // Unique ID assigned by NASDAQ to the historical order
    int64_t size       = 0; // Number of shares involved in this event
    int64_t price      = 0; // Price of the event (converted to INR ticks when loaded)
    int64_t direction  = 0; // +1 = resting Buy limit order was affected; -1 = resting Sell limit order was affected
};

// ---------------- BOT & EXECUTION STRUCTS ----------------

// A command sent FROM the Strategy (brain) TO the ExecutionEngine (simulated exchange).
struct OrderRequest {
    OrderAction action = OrderAction::PLACE;
    Side        side   = Side::BUY;
    int64_t     price  = 0; // Desired limit price in INR ticks
    int64_t     size   = 0; // Desired number of shares
};

// Represents our bot's currently active order sitting on the simulated exchange.
// Called a "Shadow Order" because real historical traders don't see it.
struct ShadowOrder {
    uint64_t id             = 0;     // Our simulator's internal order ID
    Side     side           = Side::BUY;
    int64_t  price          = 0;     // Resting price in INR ticks
    int64_t  remaining_size = 0;     // Unfilled shares left on this order
    int64_t  queue_ahead    = 0;     // Always 0 in Step 4 Naive; tracks FIFO line in Step 5
    bool     active         = false; // true = currently resting on the book; false = empty slot
};

// A receipt sent FROM ExecutionEngine TO Portfolio whenever our bot's order gets filled.
struct FillEvent {
    std::chrono::nanoseconds timestamp{0}; // When the fill happened
    Side    side    = Side::BUY;           // Did we BUY or SELL?
    int64_t price   = 0;                   // Fill price in INR ticks
    int64_t size    = 0;                   // How many shares got filled
    double  fee_inr = 0.0;                 // Exchange fee in INR (0.0 in Step 4 Naive)
};

// ---------------- SIMULATION CONTROL PANEL ----------------

// Holds all knobs and switches in one place so every module stays in sync.
struct SimConfig {
    // Friction toggles: all false = Step 4 Naive Baseline ("dream world").
    // In Steps 5-6 we will flip these to true one by one.
    bool    enable_queue        = false;
    bool    enable_latency      = false;
    bool    enable_fees         = false;
    bool    enable_partial_fills = false; // false = instant full fill; true = capped by incoming trade size

    // Capital & strategy rules (all money is in INR)
    double  usd_to_inr          = DEFAULT_USD_TO_INR; // 92.84
    double  starting_cash_inr   = 1000000.0;          // Overridden by user input in main.cpp
    bool    allow_shorting      = true;               // true = can sell at 0 inventory (negative shares)
    int64_t max_order_size      = 19;                 // 10% L1 depth cap calibrated in Step 3
    int64_t max_inventory       = 40;                 // Guardrail [-max, +max]; overridden in main.cpp
    int64_t min_spread_ticks    = 0;                  // 0 = quote any spread (Naive); raise in Step 5
    int64_t requote_cooldown_ns = 1'000'000'000;      // Wait 1 billion ns (1 second) before moving a quote
};