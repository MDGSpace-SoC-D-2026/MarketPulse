#pragma once

#include "types.hpp"
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <string>

// Streams LOBSTER message and Level-5 orderbook CSV files in lockstep,
// normalizing every USD price into exact integer INR ticks at ingestion.
class LobsterReplay {
public:
    LobsterReplay(const std::string& message_path,
                  const std::string& orderbook_path,
                  double usd_to_inr = DEFAULT_USD_TO_INR)
        : msg_file_(message_path),
          book_file_(orderbook_path),
          usd_to_inr_(usd_to_inr) {}

    bool is_open() const { return msg_file_.is_open() && book_file_.is_open(); }

    // Rewind both CSV streams back to the first row (used after peeking the opening share price)
    void reset() {
        msg_file_.clear();
        book_file_.clear();
        msg_file_.seekg(0, std::ios::beg);
        book_file_.seekg(0, std::ios::beg);
    }

    // Reads the next synchronized (Message, OrderBookSnapshot) pair; returns false at EOF
    bool next(Message& msg, OrderBookSnapshot& book) {
        std::string msg_line;
        std::string book_line;

        if (!std::getline(msg_file_, msg_line) || !std::getline(book_file_, book_line)) {
            return false;
        }
        if (msg_line.empty() || book_line.empty()) {
            return false;
        }

        // ---------------- 1. Parse Message CSV ----------------
        // LOBSTER columns: time(sec), event_type, order_id, size, price(USD*10000), direction
        const char* p   = msg_line.c_str();
        char*       end = nullptr;

        double time_sec = std::strtod(p, &end);
        if (end == p) return false;
        p = (*end == ',') ? end + 1 : end;

        msg.timestamp  = std::chrono::nanoseconds(static_cast<int64_t>(std::llround(time_sec * 1e9)));
        msg.event_type = static_cast<int>(read_int64(p));
        msg.order_id   = read_uint64(p);
        msg.size       = read_int64(p);
        int64_t raw_px = read_int64(p);
        msg.price      = to_inr_ticks(raw_px);
        msg.direction  = static_cast<int>(read_int64(p));

        // ---------------- 2. Parse OrderBook CSV (5 Levels) ----------------
        // LOBSTER columns per level i: AskPrice_i, AskSize_i, BidPrice_i, BidSize_i
        const char* bp = book_line.c_str();
        for (int i = 0; i < LOBSTER_LEVELS; ++i) {
            int64_t ask_px = read_int64(bp);
            int64_t ask_sz = read_int64(bp);
            int64_t bid_px = read_int64(bp);
            int64_t bid_sz = read_int64(bp);

            // Guard against LOBSTER dummy sentinel values (+/-9999999999) for empty levels
            if (ask_px > 0 && ask_px < 999999999LL && ask_sz > 0) {
                book.asks[i] = {to_inr_ticks(ask_px), ask_sz};
            } else {
                book.asks[i] = {0, 0};
            }

            if (bid_px > 0 && bid_px < 999999999LL && bid_sz > 0) {
                book.bids[i] = {to_inr_ticks(bid_px), bid_sz};
            } else {
                book.bids[i] = {0, 0};
            }
        }

        return true;
    }

private:
    std::ifstream msg_file_;
    std::ifstream book_file_;
    double        usd_to_inr_;

    // Fast comma-delimited integer parsers (much faster than std::stringstream)
    static int64_t read_int64(const char*& p) {
        char*   end = nullptr;
        int64_t val = std::strtoll(p, &end, 10);
        p           = (*end == ',') ? end + 1 : end;
        return val;
    }

    static uint64_t read_uint64(const char*& p) {
        char*    end = nullptr;
        uint64_t val = std::strtoull(p, &end, 10);
        p            = (*end == ',') ? end + 1 : end;
        return val;
    }

    // LOBSTER already stores USD * 10,000, so multiplying by USD/INR directly yields INR * 10,000
    int64_t to_inr_ticks(int64_t raw_usd_ticks) const {
        if (raw_usd_ticks <= 0 || raw_usd_ticks >= 999999999LL) return 0;
        return static_cast<int64_t>(std::llround(static_cast<double>(raw_usd_ticks) * usd_to_inr_));
    }
};