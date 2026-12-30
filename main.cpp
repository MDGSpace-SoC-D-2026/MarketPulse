#include "include/execution.hpp"
#include "include/portfolio.hpp"
#include "include/replay.hpp"
#include "include/strategy.hpp"
#include "include/types.hpp"

#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>

int main() {
    // Paths to our historical AMZN June 21, 2012 LOBSTER files
    const std::string msg_path  = "data/AMZN_2012-06-21_34200000_57600000_message_5.csv";
    const std::string book_path = "data/AMZN_2012-06-21_34200000_57600000_orderbook_5.csv";

    // Open both CSV files before asking the user for input
    MarketReplay replay(msg_path, book_path);
    if (!replay.is_open()) {
        std::cerr << "Error: Could not open LOBSTER CSV files in data/\n";
        return 1; // Non-zero return tells the OS the program exited with an error
    }

    SimConfig config; // Starts with Step 4 defaults: Naive mode, FX = 92.84, allow_shorting = true

    // ---------------- STEP 1: INTERACTIVE USER SETUP (INR) ----------------
    double  input_cash_inr = 0.0;
    int64_t input_inv      = 0;

    // Approximate AMZN share price in INR (~$223.81 * 92.84 = ~INR 20,778.52) for auto-sizing
    constexpr double AMZN_APPROX_PRICE_INR = 223.81 * DEFAULT_USD_TO_INR;

    std::cout << "=== MarketPulse Step 4 Configuration (INR) ===\n";
    std::cout << std::fixed << std::setprecision(2);
    std::cout << "Note: 1 AMZN share costs ~INR " << AMZN_APPROX_PRICE_INR
              << " (@ 1 USD = INR " << config.usd_to_inr << ")\n";
    std::cout << "Enter starting cash in INR (e.g. 50000 or 1000000): ";

    // Validate that the user typed a positive number
    if (!(std::cin >> input_cash_inr) || input_cash_inr <= 0.0) {
        std::cerr << "Invalid cash amount. Must be greater than 0.\n";
        return 1;
    }
    config.starting_cash_inr = input_cash_inr;

    if (config.starting_cash_inr < AMZN_APPROX_PRICE_INR) {
        std::cout << "Warning: Starting cash is less than 1 AMZN share (~INR "
                  << AMZN_APPROX_PRICE_INR << "), so 0 orders will be affordable.\n";
    }

    // Auto-calculate a safe max_inventory using 90% of cash (leaving a 10% cushion for price swings)
    int64_t auto_inv = static_cast<int64_t>((config.starting_cash_inr * 0.90) / AMZN_APPROX_PRICE_INR);
    if (auto_inv < 1) auto_inv = 1;

    std::cout << "Enter max inventory shares (or 0 to auto-set to " << auto_inv << " shares): ";
    if (!(std::cin >> input_inv) || input_inv < 0) {
        std::cerr << "Invalid inventory limit.\n";
        return 1;
    }
    // Ternary operator: if user typed 0, use auto_inv; otherwise use what they typed
    config.max_inventory = (input_inv == 0) ? auto_inv : input_inv;

    std::cout << "\nRunning simulation...\n";

    // Speed optimization: now that interactive input is done, decouple C++ I/O from slow C I/O
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    // ---------------- STEP 2: INITIALIZE ENGINE MODULES ----------------
    SimpleMarketMaker strategy(config);               // The brain
    ExecutionEngine   engine(config);                 // The simulated exchange
    Portfolio         portfolio(config.starting_cash_inr); // The INR accountant

    Message           msg;
    OrderBookSnapshot book;
    OrderBookSnapshot last_valid_book; // Saved so we can value final inventory at market close

    uint64_t total_ticks         = 0;
    uint64_t total_market_volume = 0;

    // Start a real-world stopwatch to measure how fast our C++ engine runs
    auto wall_start = std::chrono::steady_clock::now();

    // ---------------- STEP 3: MAIN TICK-BY-TICK SIMULATION LOOP ----------------
    while (replay.next(msg, book)) {
        ++total_ticks;

        // Count real market traded shares (event 4 = visible trade, event 5 = hidden trade)
        // so we can calculate our bot's Market Participation % at the end.
        if (msg.event_type == 4 || msg.event_type == 5) {
            if (msg.size > 0) total_market_volume += static_cast<uint64_t>(msg.size);
        }
        if (book.has_valid_bbo()) {
            last_valid_book = book;
        }

        // ORDER MATTERS (Prevents Lookahead Bias!):
        // We MUST check fills FIRST (step A) before letting the bot place new orders (step C).
        // Otherwise, the bot would peek at a trade that already happened and pretend it had
        // an order sitting there beforehand!

        // (A) Check if this new market tick filled orders our bot placed on EARLIER ticks
        auto fills = engine.on_market_tick(msg, book);
        for (const auto& fill : fills) {
            portfolio.on_fill(fill);
        }

        // (B) Recalculate live INR equity & check if Max Drawdown hit a new worst point
        portfolio.mark_to_market(book);

        // (C) Ask the Strategy for new PLACE / CANCEL commands based on updated book & collateral
        double free_collateral = book.has_valid_bbo() ? portfolio.free_collateral_ticks(book) : 0.0;
        auto requests = strategy.on_market_data(
            msg, book, portfolio.inventory(), free_collateral,
            engine.active_bid(), engine.active_ask()
        );

        // (D) Send the Strategy's commands to the ExecutionEngine for FUTURE ticks
        engine.process_requests(requests, portfolio.inventory());
    }

    // Stop the stopwatch and compute runtime in milliseconds
    auto wall_end = std::chrono::steady_clock::now();
    double elapsed_ms = std::chrono::duration<double, std::milli>(wall_end - wall_start).count();

    // ---------------- STEP 4: PRINT FINAL INR SCORECARD ----------------
    std::cout << "Replayed " << total_ticks << " ticks in " << elapsed_ms << " ms.\n\n";
    portfolio.print_summary(last_valid_book, total_market_volume, config);
    return 0;
}