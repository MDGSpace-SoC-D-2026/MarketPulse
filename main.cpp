#include <iostream>
#include <fstream>
#include <sstream>   // Lets us slice a CSV line at every comma
#include <string>
#include <array>     // Holds fixed-size lists of 5 bid levels and 5 ask levels
#include <cstdint>   // Gives us int64_t (large 64-bit whole numbers)
#include <cmath>     // Gives us std::llround (safe rounding to integer)
#include <iomanip>   // Formats decimal places (like 2 digits for paise)
#include <chrono>

// Current USD to INR rate (change this one line anytime to update the rate)
constexpr double USD_TO_INR = 92.84;

// Helper: converts LOBSTER's integer price ticks (USD * 10,000) into Rupees
double ticks_to_inr(int64_t price_ticks) {
    return (price_ticks / 10000.0) * USD_TO_INR;
}

// ------------------------------------------------------------------
// 1. Data containers (structs)
// ------------------------------------------------------------------

struct PriceLevel {
    int64_t price = 0;  // Raw LOBSTER ticks (USD * 10,000) kept exact for engine math
    int64_t size  = 0;  // Number of shares waiting at this price level
};

struct Message {
    std::chrono::nanoseconds exch_time{0};  // Exchange timestamp in nanoseconds after midnight
    int     event_type   = 0;  // 1=Add, 2=Cancel, 3=Delete, 4=Exec, 5=HiddenExec
    int64_t order_id     = 0;
    int64_t size         = 0;
    int64_t price        = 0;  // Raw LOBSTER ticks
    int     direction    = 0;  // 1 = Buy (Bid), -1 = Sell (Ask)
};

struct OrderBookSnapshot {
    std::array<PriceLevel, 5> asks;  // asks[0] = Best Ask ... asks[4] = Level 5 Ask
    std::array<PriceLevel, 5> bids;  // bids[0] = Best Bid ... bids[4] = Level 5 Bid
};

struct MarketFrame {
    Message           msg;
    OrderBookSnapshot book;
};

// ------------------------------------------------------------------
// 2. Parser functions (turn one CSV text line into a struct)
// ------------------------------------------------------------------

Message parse_message(const std::string& line) {
    std::stringstream ss(line);
    std::string token;
    Message m;

    // Column 1: Seconds after midnight -> multiply by 1e9 for exact integer nanoseconds
    std::getline(ss, token, ',');
    m.exch_time = std::chrono::nanoseconds(
    static_cast<int64_t>(std::llround(std::stod(token) * 1e9))
);

    // Columns 2 to 6: slice at each comma and convert text to numbers
    std::getline(ss, token, ','); m.event_type = std::stoi(token);
    std::getline(ss, token, ','); m.order_id   = std::stoll(token);
    std::getline(ss, token, ','); m.size       = std::stoll(token);
    std::getline(ss, token, ','); m.price      = std::stoll(token);
    std::getline(ss, token, ','); m.direction  = std::stoi(token);

    return m;
}

OrderBookSnapshot parse_orderbook(const std::string& line) {
    std::stringstream ss(line);
    std::string token;
    OrderBookSnapshot ob;

    // LOBSTER orderbook rows repeat 5 times: AskPrice, AskSize, BidPrice, BidSize
    for (int i = 0; i < 5; i++) {
        std::getline(ss, token, ','); ob.asks[i].price = std::stoll(token);
        std::getline(ss, token, ','); ob.asks[i].size  = std::stoll(token);
        std::getline(ss, token, ','); ob.bids[i].price = std::stoll(token);
        std::getline(ss, token, ','); ob.bids[i].size  = std::stoll(token);
    }

    return ob;
}

// ------------------------------------------------------------------
// 3. Main program
// ------------------------------------------------------------------

int main() {
    std::ifstream msg_file("data/AMZN_2012-06-21_34200000_57600000_message_5.csv");
    std::ifstream ob_file("data/AMZN_2012-06-21_34200000_57600000_orderbook_5.csv");

    if (!msg_file.is_open() || !ob_file.is_open()) {
        std::cout << "Error: Could not open CSV files!\n";
        return 1;
    }

    std::string msg_line, ob_line;
    int row = 1;

    // Test our parser on the first 3 rows before loading the whole day
    while (row <= 3 && std::getline(msg_file, msg_line) && std::getline(ob_file, ob_line)) {
        MarketFrame frame;
        frame.msg  = parse_message(msg_line);
        frame.book = parse_orderbook(ob_line);

        std::cout << "================ Frame #" << row << " ================\n";
        std::cout << "Time (s)  : " << std::fixed << std::setprecision(6)
          << (frame.msg.exch_time.count() / 1e9) << "\n";
        std::cout << "Event     : Type " << frame.msg.event_type
                  << " | " << (frame.msg.direction == 1 ? "BUY" : "SELL")
                  << " " << frame.msg.size << " shares @ Rs. "
                  << std::setprecision(2) << ticks_to_inr(frame.msg.price) << "\n";

        std::cout << "Order Book (Top 5 Levels in INR):\n";
        for (int i = 0; i < 5; i++) {
            std::cout << "  L" << (i + 1)
                      << " | BID: Rs. " << ticks_to_inr(frame.book.bids[i].price)
                      << " (" << frame.book.bids[i].size << ")"
                      << "  ||  ASK: Rs. " << ticks_to_inr(frame.book.asks[i].price)
                      << " (" << frame.book.asks[i].size << ")\n";
        }
        std::cout << "\n";
        row++;
    }

    return 0;
}