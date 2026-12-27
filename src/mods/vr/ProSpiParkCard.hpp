#pragma once
#include "ProSpiMatchDay.hpp"

namespace uevr::prospi::matchday {

// One canonical, bounded text record. No paths, game addresses, live
// commands, controller maps, profile-wide defaults or feature switches.
struct ParkCard {
    static constexpr size_t max_bytes = 4096;
    std::array<Seat,seats::count> poses{};
    std::array<uint64_t,views*2> tv_rows{};
    unsigned favorite{};
    static bool safe_name(std::string_view name) noexcept {
        return !name.empty() && name.size()<=32 &&
            name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")==name.npos;
    }
    bool valid_for(unsigned park, bool legacy) const noexcept {
        if (park>=tv::park_count(legacy) || favorite>poses.size()) { return false; }
        for (const auto& pose:poses) {
            if (pose.valid && !seats::valid(pose)) { return false; }
        }
        if (favorite>seats::presets && !poses[favorite-1].valid) { return false; }
        for (unsigned i=0; i<tv_rows.size(); ++i) {
            if (tv_rows[i] && (legacy || !decode_row(i,tv_rows[i]))) { return false; }
        }
        return true;
    }
    std::string encode_for(unsigned park, bool legacy) const {
        if (!valid_for(park,legacy)) { return {}; }
        std::string out=legacy?"PS25:1\n":"EB:1\n";
        out+=std::to_string(park)+"\n"+std::to_string(favorite)+"\n";
        for (const auto& pose:poses) { out+=(pose.valid ? seats::encode(pose) : "-")+"\n"; }
        if (!legacy) { for (const auto value:tv_rows) { out+=std::to_string(value)+"\n"; } }
        return out;
    }
    static std::optional<ParkCard> parse(std::string_view text,unsigned park,bool legacy) noexcept {
        if (text.empty() || text.size()>max_bytes || park>=parks) { return {}; }
        const auto line=[&]() {
            const auto n=text.find('\n');
            if (n==text.npos) { return std::string_view{}; }
            const auto head=text.substr(0,n);
            text.remove_prefix(n+1);
            return head;
        };
        const auto read=[&](auto& value) {
            const auto part=line();
            if (part.empty() || (part.size()>1 && part.front()=='0')) { return false; }
            const auto end=part.data()+part.size();
            const auto parsed=std::from_chars(part.data(),end,value);
            return parsed.ec==std::errc{} && parsed.ptr==end;
        };
        ParkCard card;
        unsigned id{};
        if (line()!=(legacy?"PS25:1":"EB:1") || !read(id) || id!=park || !read(card.favorite)) { return {}; }
        for (auto& pose:card.poses) {
            const auto row=line();
            if (row=="-") { continue; }
            pose=seats::decode(row);
            if (!pose.valid) { return {}; }
        }
        if (!legacy) { for (auto& value:card.tv_rows) { if (!read(value)) { return {}; } } }
        if (!text.empty() || !card.valid_for(park,legacy)) { return {}; }
        return card;
    }
    static std::optional<ParkCard> capture(State& md, unsigned park, bool legacy) {
        if (park>=tv::park_count(legacy)) { return {}; }
        std::scoped_lock guard{md.stand.edit};
        if (md.stand.park.load()!=park) { return {}; }
        const auto& lib=md.stand.library(legacy);
        ParkCard card;
        card.poses=lib.book.rows[park];
        card.favorite=lib.favorites[park];
        if (!legacy) {
            for (unsigned i=0;i<views*2;++i) { card.tv_rows[i]=md.trims.rows[park*views*2+i].load(); }
        }
        return card;
    }
    bool apply(State& md,unsigned park,bool legacy) const {
        if (!valid_for(park,legacy)) { return false; }
        std::scoped_lock guard{md.stand.edit};
        if (md.stand.park.load()!=park || md.stand.command.load()!=Command::none ||
            md.stand.armed.load()!=Mode::manual) { return false; }
        auto& lib=md.stand.library(legacy);
        lib.book.rows[park]=poses;
        lib.favorites[park]=favorite;
        if (!legacy) {
            for (unsigned i=0;i<views*2;++i) { md.trims.rows[park*views*2+i].store(tv_rows[i]); }
        }
        return true;
    }
};
} // namespace uevr::prospi::matchday
